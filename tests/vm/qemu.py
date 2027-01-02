"""Virtual machines with QEMU and the OVMF firmware."""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import time

from . import base

OVMF = Path(os.environ.get("OVMF_DIR", "/usr/share/OVMF"))
CHIPSETS = {None: "q35", "q35": "q35", "i440fx": "pc"}
DISPLAYS = {
    base.VGA: ["-vga", "std"],
    # OVMF's QemuVideoDxe drives this card, but never installed its INT 10h
    # handler for it, in any version.
    base.OTHER_VGA: ["-vga", "cirrus"],
    base.NO_VGA: ["-vga", "none", "-device", "bochs-display,id=bochs,romfile="],
    # No stock QEMU has these two properties, see 300_windows/qemu-high-vga.patch.
    base.HIGH_VGA: ["-vga", "none", "-device", "VGA,x-64bit-bar=on,x-vga-leaves-vbe=on"],
}
KEYS = {"enter": "ret", "space": "spc"}


def drive(options, path):
    return ["-drive", f"{options},format=raw,file=" + str(path.resolve()).replace(",", ",,")]


def monitor_words(raw, count):
    # The monitor prefixes every eight-byte row with its address.
    data = bytes(int(b, 16) for row in raw.splitlines() for b in row.partition(":")[2].split())
    return struct.unpack(f"<{count}H", data)


class Qemu(base.VirtualMachine):
    program = "qemu-system-x86_64"
    process = None

    @classmethod
    def capabilities(cls):
        found = {base.CHOOSE_FIRMWARE, base.CHOOSE_CHIPSET, base.CHOOSE_DISPLAY, base.SECURE_BOOT, base.READ_MEMORY}
        properties = subprocess.check_output([cls.program, "-device", "VGA,help"], text=True)
        if "x-64bit-bar" in properties and "x-vga-leaves-vbe" in properties:
            found.add(base.HIGH_FRAMEBUFFER)
        return found

    def command(self):
        machine = self.machine
        code = machine.code or OVMF / ("OVMF_CODE_4M.secboot.fd" if machine.secure_boot else "OVMF_CODE_4M.fd")
        variables = machine.vars or shutil.copyfile(OVMF / "OVMF_VARS_4M.fd", self.work / "default-vars.fd")
        # WinPE needs the second serial port to send anything to the first.
        cmd = [self.program, "-machine", f"{CHIPSETS[machine.chipset]},accel=tcg,smm=on", "-cpu", "Nehalem",
               "-m", str(machine.memory_mb), "-smp", "2", "-no-reboot", "-nic", "none", *DISPLAYS[machine.display],
               "-display", "none", "-qmp", "stdio", "-serial", "file:serial", "-serial", "file:com2",
               *drive("if=pflash,readonly=on", code), *drive("if=pflash", variables), *drive("if=ide", machine.disk)]
        if machine.secure_boot:
            cmd += ["-global", "driver=cfi.pflash01,property=secure,value=on"]
        return cmd

    def start(self):
        self.process = subprocess.Popen(self.command(), cwd=self.work, stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, text=True)
        if "QMP" not in json.loads(self.process.stdout.readline() or "{}"):
            raise RuntimeError("Missing QMP greeting")
        self.qmp("qmp_capabilities")
        if self.machine.display == base.NO_VGA:
            self.check_bochs()

    def stop(self):
        if self.process is None:
            return
        process, self.process = self.process, None
        with process:  # closes the pipes
            if process.poll() is None:
                try:
                    process.communicate('{"execute":"quit"}\n', timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.communicate()

    def running(self):
        status = self.process.poll() if self.process else 0
        if status:
            raise RuntimeError(f"QEMU failed with status {status}")
        return status is None

    def serial(self):
        return (self.work / "serial").read_bytes()

    def screenshot(self, path):
        self.qmp("screendump", filename=str(path.resolve()))

    def press(self, *keys):
        self.qmp("send-key", keys=[{"type": "qcode", "data": KEYS.get(k, k)} for k in keys])
        time.sleep(0.2)

    def read_words(self, address, count):
        raw = self.qmp("human-monitor-command", **{"command-line": f"xp /{2 * count}bx {address:#x}"})
        return monitor_words(raw, count)

    def save_memory(self, path, address, size):
        self.qmp("pmemsave", val=address, size=size, filename=str(path.resolve()))

    def framebuffer_address(self):
        bars = [region["address"] for bus in self.qmp("query-pci") for dev in bus["devices"]
                if dev["class_info"]["class"] == 0x0300 for region in dev["regions"] if region["bar"] == 0]
        if len(bars) != 1 or bars[0] < 1 << 32:
            raise RuntimeError(f"Expected one VGA framebuffer BAR at or above 4 GiB, got {bars!r}")
        return bars[0]

    def check_bochs(self):
        # Standard VGA shares the same PCI ID. Require class 0380, no ROM or
        # I/O BAR, and no second display anywhere on the PCI bus.
        pending = [dev for bus in self.qmp("query-pci") for dev in bus["devices"]]
        displays = []
        while pending:
            dev = pending.pop()
            pending.extend(dev.get("pci_bridge", {}).get("devices", []))
            code = dev["class_info"]["class"]
            if code == 1 or code >> 8 == 3:
                bars = sorted((r["bar"], r["type"]) for r in dev["regions"])
                displays.append((dev["qdev_id"], code, bars))
        if displays != [("bochs", 0x0380, [(0, "memory"), (2, "memory")])]:
            raise RuntimeError(f"Expected a single non-VGA Bochs display, got {displays!r}")

    def qmp(self, command, **args):
        self.process.stdin.write(json.dumps({"execute": command, "arguments": args}) + "\n")
        self.process.stdin.flush()
        for line in self.process.stdout:
            reply = json.loads(line)
            if "error" in reply:
                raise RuntimeError(reply["error"])
            if "return" in reply:
                return reply["return"]
        raise RuntimeError("QEMU exited before replying")
