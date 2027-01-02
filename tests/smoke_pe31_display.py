#!/usr/bin/env python3
"""Test UefiSeven with Notepad on a disposable WinPE VM."""
import argparse
import json
import mmap
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import time

# Fixed places in the handler image, shared with Int10hHandler.asm and
# UefiSeven.h: the display record, the far pointer to the record in use and
# the entry. The 16 bytes of an intact record add up to RECORD_SUM.
IMAGE_RECORD = 0x200
RECORD_POINTER = 0x210
ENTRY = 0x214
RECORD_SUM = 0x5a
# Flags at offset 12 of the record.
RECORD_MODE = 0x01
RECORD_VGA = 0x04
MEMORY_MB = 1536


def qmp(vm, command, **args):
    vm.stdin.write(json.dumps({"execute": command, "arguments": args}) + "\n")
    vm.stdin.flush()
    for line in vm.stdout:
        reply = json.loads(line)
        if "error" in reply:
            raise RuntimeError(reply["error"])
        if "return" in reply:
            return reply["return"]
    raise RuntimeError("QEMU exited before replying")


def monitor_words(raw, count):
    # The monitor prefixes every eight-byte row with its address.
    data = bytes(int(b, 16) for row in raw.splitlines() for b in row.partition(":")[2].split())
    return struct.unpack(f"<{count}H", data)


def check_bochs(vm):
    # Standard VGA shares the same PCI ID. Require class 0380, no ROM or
    # I/O BAR, and no second display anywhere on the PCI bus.
    pending = [dev for bus in qmp(vm, "query-pci") for dev in bus["devices"]]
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


def vga_bar(vm):
    bars = [region["address"] for bus in qmp(vm, "query-pci") for dev in bus["devices"]
            if dev["class_info"]["class"] == 0x0300 for region in dev["regions"] if region["bar"] == 0]
    if len(bars) != 1 or bars[0] < 1 << 32:
        raise RuntimeError(f"Expected one VGA framebuffer BAR at or above 4 GiB, got {bars!r}")
    return bars[0]


def copied_video_modes(vm, work, vectors):
    # Windows runs the handler on its own copy of low memory, so the byte at
    # physical 0x449 never changes. Find the copy by the interrupt vectors at
    # its start. Skip the first megabyte: reading planar video memory has
    # side effects.
    ram = work / "ram"
    qmp(vm, "pmemsave", val=1 << 20, size=(MEMORY_MB - 1) << 20, filename=str(ram))
    with ram.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        ram.unlink()
        return [data[match.start() + 0x449] for match in re.finditer(re.escape(vectors), data)]


def read_screen(ppm, compact=False, crop="512x360+0+0"):
    # English WinPE opens cmd, Notepad and Find at the top left. Only
    # enlarge the small system font for OCR. Keep the full guest screenshot.
    gray = subprocess.check_output([shutil.which("magick") or "convert", ppm, "-colorspace", "gray",
                                    *(["-crop", crop] if crop else []), "-resize", "300%", "+repage", "pgm:-"],
                                   timeout=10)
    # At 640x480 the two title bars are close enough that sparse text
    # detection skips the inactive Notepad title behind the Find dialog.
    text = subprocess.check_output(["tesseract", "stdin", "stdout", "-l", "eng", "--psm", "6" if compact else "11"],
                                   input=gray, timeout=10).decode()
    return " ".join(text.lower().split())


def exercise(vm, work, no_vga, high_vga=False):
    if "QMP" not in json.loads(vm.stdout.readline()):
        raise RuntimeError("Missing QMP greeting")
    qmp(vm, "qmp_capabilities")
    if no_vga:
        check_bochs(vm)
    ppm = work / "screen.ppm"
    deadline = time.monotonic() + 300
    while time.monotonic() < deadline:
        if vm.poll() is not None:
            raise RuntimeError("QEMU exited during startup")
        if (work / "serial").exists() and re.search(rb"UEFISEVEN_WPEINIT_0\s", (work / "serial").read_bytes()):
            break
        time.sleep(1)
    else:
        qmp(vm, "screendump", filename=str(ppm))
        raise RuntimeError("Missing successful wpeinit marker on COM1")


    def read_words(physical, count):
        raw = qmp(vm, "human-monitor-command", **{"command-line": f"xp /{2 * count}bx {physical:#x}"})
        return monitor_words(raw, count)

    offset, segment = read_words(0x40, 2)
    if offset != ENTRY or not segment:
        qmp(vm, "screendump", filename=str(ppm))
        raise RuntimeError(f"Unexpected INT 10h handler at {segment:04X}:{offset:04X}")
    address = f"{segment:04X}:{offset:04X}"
    # The handler reads the display record through the pointer in its image.
    # It names the handler's reserved page, or 0040:00F0 if the handler had to
    # go to the video ROM area. What else is at 0040:00F0 says nothing here:
    # the firmware may leave any bytes there. test_handoff.c checks that they
    # are not touched.
    image = segment << 4
    record_offset, record_segment = read_words(image + RECORD_POINTER, 2)
    location = (record_segment << 4) + record_offset
    if location != (0x4f0 if image == 0xc0000 else image + IMAGE_RECORD):
        qmp(vm, "screendump", filename=str(ppm))
        raise RuntimeError(f"Unexpected display record at {record_segment:04X}:{record_offset:04X}")
    # With Windows running, the record must be intact. It offers the linear
    # mode below 4 GiB, and says whether the card has VGA registers. Compare
    # its pitch and resolution to the actual scanout after the Windows loader
    # has had a chance to switch.
    record = read_words(location, 8)
    width, height, pitch = record[:3]
    flags = (0 if high_vga else RECORD_MODE) | (0 if no_vga else RECORD_VGA)
    if (sum(struct.pack("<8H", *record)) & 255 != RECORD_SUM or
            record[6] & (RECORD_MODE | RECORD_VGA) != flags):
        qmp(vm, "screendump", filename=str(ppm))
        raise RuntimeError(f"Display record at {location:#x}: " + struct.pack("<8H", *record).hex())
    qmp(vm, "screendump", filename=str(ppm))
    with ppm.open("rb") as stream:
        stream.readline()
        size = tuple(map(int, stream.readline().split()))
    if high_vga:
        # No linear mode may be described. Windows must have switched to mode
        # 12h through the handler, which notes that in the copy it works on.
        modes = copied_video_modes(vm, work, struct.pack("<512H", *read_words(0, 512)))
        if (width, height, pitch) != (0, 0, 0) or modes != [0x12] or size != (640, 480):
            raise RuntimeError(f"VBE {width}x{height}, pitch {pitch}, video modes {modes}, screen {size}")
        print("display record " + struct.pack("<8H", *record).hex() + ", current video mode 12h")
        width, height = size
    elif size != (width, height) or pitch < width * 4:
        raise RuntimeError(f"VBE {width}x{height}, pitch {pitch}, screen {size}")
    print(f"wpeinit succeeded, INT 10h at {address}, {width}x{height}, pitch {pitch}", flush=True)

    def expect(*labels):
        end = time.monotonic() + 45
        while time.monotonic() < end:
            qmp(vm, "screendump", filename=str(ppm))
            text = read_screen(ppm, compact=size == (640, 480))
            if all(label in text for label in labels):
                print(text, flush=True)
                return
            time.sleep(1)
        raise RuntimeError(f"Expected {labels!r}, last OCR was {text!r}")

    def press(*keys):
        qmp(vm, "send-key", keys=[{"type": "qcode", "data": k} for k in keys])
        time.sleep(0.2)

    expect("wpeinit returned")
    for k in (*"notepad", "ret"):
        press(k)
    # Active title bars use a blue gradient that can hide the title from
    # OCR. Check the menu now, then read the inactive title behind Find.
    expect("file edit format", "view help")
    for k in "efi only":
        press("spc" if k == " " else k)
    press("ctrl", "f")
    expect("notepad", "efi only", "match case")
    return address


def qemu_command(code, no_vga=False, secure_boot=False, high_vga=False):
    # Run in a directory holding pe.img and vars.fd. COM1 goes to ./serial.
    video = ["-vga", "std"]
    if no_vga:
        video = ["-vga", "none", "-device", "bochs-display,id=bochs,romfile="]
    if high_vga:
        # No stock QEMU has these two properties, see qemu-high-vga.patch.
        video = ["-vga", "none", "-device", "VGA,x-64bit-bar=on,x-vga-leaves-vbe=on"]
    cmd = ["qemu-system-x86_64", "-machine", "q35,accel=tcg,smm=on", "-cpu", "Nehalem",
           "-m", str(MEMORY_MB), "-smp", "2", "-no-reboot", "-nic", "none", *video,
           "-display", "none", "-qmp", "stdio", "-serial", "file:serial", "-serial", "file:com2",
           "-drive", f"if=pflash,format=raw,readonly=on,file={code.resolve()}",
           "-drive", "if=pflash,format=raw,file=vars.fd", "-drive", "if=ide,format=raw,file=pe.img"]
    if secure_boot:
        cmd += ["-global", "driver=cfi.pflash01,property=secure,value=on"]
    return cmd


def stop(vm):
    if vm.poll() is None:
        try:
            vm.communicate('{"execute":"quit"}\n', timeout=10)
        except subprocess.TimeoutExpired:
            vm.kill()
            vm.communicate()


def run(args, work):
    disk = work / "pe.img"
    shutil.copyfile(args.disk, disk)
    shutil.copyfile(args.vars, work / "vars.fd")
    log = ["mtype", "-i", f"{disk}@@1M", "::/EFI/Boot/UefiSeven.log"]
    if subprocess.run(log, capture_output=True).returncode == 0:
        raise ValueError("Use a fresh disk without an old UefiSeven.log")
    cmd = qemu_command(args.code, args.no_vga, args.secure_boot, args.high_vga)
    with subprocess.Popen(cmd, cwd=work, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as vm:
        try:
            address = exercise(vm, work, args.no_vga, args.high_vga)
            if args.high_vga:
                bar = vga_bar(vm)
        finally:
            stop(vm)
            if (work / "screen.ppm").exists():
                with args.screenshot.open("xb") as output:
                    output.write((work / "screen.ppm").read_bytes())
    data = subprocess.check_output(log, text=True)
    expected = [f"Int10h IVT entry modified to point at {address}",
                "Pre-boot Int10h sanity check success", "Launch: Found the Windows boot manager GUID"]
    if args.secure_boot:
        expected.append("SecureBoot=1")
    if args.high_vga:
        # The address that UefiSeven saw must be the one of the real BAR.
        expected += [f"FrameBufferBase = {bar:x}\n",
                     "Video plan: framebuffer above 4 GiB, no VBE modes, VGA mode 12h on request"]
    else:
        expected.append("Video plan: linear VBE mode, " + ("no VGA registers of its own" if args.no_vga else "VGA mode 12h on request"))
    for line in expected:
        if line.lower() not in data.lower():
            raise RuntimeError(f"Missing {line!r} from UefiSeven.log\n{data[-800:]}")
    print("UefiSeven and WinPE Notepad display passed" +
          (f" in mode 12h with the framebuffer at {bar:#x}" if args.high_vga else "") +
          (" with Secure Boot" if args.secure_boot else ""))


if __name__ == "__main__":
    ovmf = Path(os.environ.get("OVMF_DIR", "/usr/share/OVMF"))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disk", type=Path, help="fresh disk built by create_pe31.py")
    parser.add_argument("--screenshot", type=Path, required=True, help="new PPM file for the last QEMU screen")
    parser.add_argument("--secure-boot", action="store_true", help="require SecureBoot=1 and pre-enrolled --vars")
    parser.add_argument("--code", type=Path, help="read-only firmware")
    parser.add_argument("--vars", type=Path, default=ovmf / "OVMF_VARS_4M.fd", help="OVMF variable store to copy")
    video = parser.add_mutually_exclusive_group()
    video.add_argument("--no-vga", action="store_true", help="use a non-VGA Bochs display without an option ROM")
    video.add_argument("--high-vga", action="store_true",
                       help="framebuffer above 4 GiB, needs a QEMU with qemu-high-vga.patch on PATH")
    args = parser.parse_args()
    if args.code is None:
        args.code = ovmf / ("OVMF_CODE_4M.secboot.fd" if args.secure_boot else "OVMF_CODE_4M.fd")
    if args.secure_boot and args.vars == ovmf / "OVMF_VARS_4M.fd":
        parser.error("supply pre-enrolled --vars for --secure-boot")
    if args.screenshot.exists():
        parser.error("choose a new screenshot path")
    with tempfile.TemporaryDirectory() as tmp:
        run(args, Path(tmp).resolve())
