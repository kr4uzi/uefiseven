#!/usr/bin/env python3
"""Test UefiSeven with Notepad on a disposable WinPE VM."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import time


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


def read_screen(ppm, compact=False):
    # English WinPE opens cmd, Notepad and Find at the top left. Only
    # enlarge the small system font for OCR. Keep the full guest screenshot.
    gray = subprocess.check_output([shutil.which("magick") or "convert", ppm, "-colorspace", "gray",
                                    "-crop", "512x360+0+0", "-resize", "300%", "+repage", "pgm:-"], timeout=10)
    # At 640x480 the two title bars are close enough that sparse text
    # detection skips the inactive Notepad title behind the Find dialog.
    text = subprocess.check_output(["tesseract", "stdin", "stdout", "-l", "eng", "--psm", "6" if compact else "11"],
                                   input=gray, timeout=10).decode()
    return " ".join(text.lower().split())


def exercise(vm, work, no_vga):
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
    if offset != 512 or not segment:
        qmp(vm, "screendump", filename=str(ppm))
        raise RuntimeError(f"Unexpected INT 10h handler at {segment:04X}:{offset:04X}")
    address = f"{segment:04X}:{offset:04X}"
    # VBE mode information starts at +256. Compare its pitch and resolution
    # to the actual scanout after the Windows loader has had a chance to switch.
    pitch, width, height = read_words((segment << 4) + 256 + 16, 3)
    qmp(vm, "screendump", filename=str(ppm))
    with ppm.open("rb") as stream:
        stream.readline()
        size = tuple(map(int, stream.readline().split()))
    if size != (width, height) or pitch < width * 4:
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


def run(args, work):
    disk = work / "pe.img"
    shutil.copyfile(args.disk, disk)
    shutil.copyfile(args.vars, work / "vars.fd")
    log = ["mtype", "-i", f"{disk}@@1M", "::/EFI/Boot/UefiSeven.log"]
    if subprocess.run(log, capture_output=True).returncode == 0:
        raise ValueError("Use a fresh disk without an old UefiSeven.log")
    video = ["-vga", "std"]
    if args.no_vga:
        video = ["-vga", "none", "-device", "bochs-display,id=bochs,romfile="]
    cmd = ["qemu-system-x86_64", "-machine", "q35,accel=tcg,smm=on", "-cpu", "Nehalem",
           "-m", "1536", "-smp", "2", "-no-reboot", "-nic", "none", *video,
           "-display", "none", "-qmp", "stdio", "-serial", "file:serial", "-serial", "file:com2",
           "-drive", f"if=pflash,format=raw,readonly=on,file={args.code.resolve()}",
           "-drive", "if=pflash,format=raw,file=vars.fd", "-drive", "if=ide,format=raw,file=pe.img"]
    if args.secure_boot:
        cmd += ["-global", "driver=cfi.pflash01,property=secure,value=on"]
    with subprocess.Popen(cmd, cwd=work, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as vm:
        try:
            address = exercise(vm, work, args.no_vga)
        finally:
            if vm.poll() is None:
                try:
                    vm.communicate('{"execute":"quit"}\n', timeout=10)
                except subprocess.TimeoutExpired:
                    vm.kill()
                    vm.communicate()
            if (work / "screen.ppm").exists():
                with args.screenshot.open("xb") as output:
                    output.write((work / "screen.ppm").read_bytes())
    data = subprocess.check_output(log, text=True)
    expected = [f"Int10h IVT entry modified to point at {address}",
                "Pre-boot Int10h sanity check success", "Launch: Found the Windows boot manager GUID"]
    if args.secure_boot:
        expected.append("SecureBoot=1")
    # Mode 12h is opt-in and this test never sets legacy_vga=1.
    expected.append("Mode 12h candidate: disabled")
    for line in expected:
        if line.lower() not in data.lower():
            raise RuntimeError(f"Missing {line!r} from UefiSeven.log\n{data[-800:]}")
    print("UefiSeven and WinPE Notepad display passed" + (" with Secure Boot" if args.secure_boot else ""))


if __name__ == "__main__":
    ovmf = Path(os.environ.get("OVMF_DIR", "/usr/share/OVMF"))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disk", type=Path, help="fresh disk built by create_pe31.py")
    parser.add_argument("--screenshot", type=Path, required=True, help="new PPM file for the last QEMU screen")
    parser.add_argument("--secure-boot", action="store_true", help="require SecureBoot=1 and pre-enrolled --vars")
    parser.add_argument("--code", type=Path, help="read-only firmware")
    parser.add_argument("--vars", type=Path, default=ovmf / "OVMF_VARS_4M.fd", help="OVMF variable store to copy")
    parser.add_argument("--no-vga", action="store_true", help="use a non-VGA Bochs display without an option ROM")
    args = parser.parse_args()
    if args.code is None:
        args.code = ovmf / ("OVMF_CODE_4M.secboot.fd" if args.secure_boot else "OVMF_CODE_4M.fd")
    if args.secure_boot and args.vars == ovmf / "OVMF_VARS_4M.fd":
        parser.error("supply pre-enrolled --vars for --secure-boot")
    if args.screenshot.exists():
        parser.error("choose a new screenshot path")
    with tempfile.TemporaryDirectory() as tmp:
        run(args, Path(tmp).resolve())
