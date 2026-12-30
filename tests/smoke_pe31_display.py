#!/usr/bin/env python3
"""Test UefiSeven with Notepad or a Windows stop screen on a disposable WinPE VM."""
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


def enable_crash_test(work):
    # Only the disposable disk copy is writable. Modify one PS/2 driver value.
    from hivex import Hivex
    from hivex.hive_types import REG_DWORD

    image = ["mcopy", "-i", f"{work / 'pe.img'}@@1M"]
    wim = "::/sources/boot.wim"
    path = "/Windows/System32/config/SYSTEM"
    subprocess.run([*image, wim, "boot.wim"], cwd=work, check=True)
    subprocess.run(["wimlib-imagex", "extract", "boot.wim", "1", path], cwd=work, check=True,
                   stdout=subprocess.DEVNULL)
    hive = Hivex(str(work / "SYSTEM"), write=True)

    def node(*parts):
        key = hive.root()
        for part in parts:
            key = hive.node_get_child(key, part)
            if not key:
                raise RuntimeError(f"Missing SYSTEM key {part}")
        return key

    number = hive.value_dword(hive.node_get_value(node("Select"), "Default"))
    control = f"ControlSet{number:03d}"
    settings = node(control, "Control", "CrashControl")
    if hive.value_dword(hive.node_get_value(settings, "AutoReboot")) != 0:
        raise RuntimeError("Expected WinPE with automatic restart disabled")
    hive.node_set_value(node(control, "Services", "i8042prt", "Parameters"),
                        {"key": "CrashOnCtrlScroll", "t": REG_DWORD, "value": struct.pack("<I", 1)})
    hive.commit(None)
    subprocess.run(["wimlib-imagex", "update", "boot.wim", "1"], cwd=work, check=True,
                   input=f"add SYSTEM {path}\n", text=True, stdout=subprocess.DEVNULL)
    subprocess.run([*image, "-o", "boot.wim", wim], cwd=work, check=True)


def read_screen(ppm, crash=False, compact=False):
    # English WinPE opens cmd, Notepad and Find at the top left. Only
    # enlarge the small system font for OCR. Keep the full guest screenshot.
    region = ["-negate"] if crash else ["-crop", "512x360+0+0"]
    gray = subprocess.check_output([shutil.which("magick") or "convert", ppm, "-colorspace", "gray",
                                    *region, "-resize", "300%", "+repage", "pgm:-"], timeout=10)
    # At 640x480 the two title bars are close enough that sparse text
    # detection skips the inactive Notepad title behind the Find dialog.
    segmentation = "6" if crash or compact else "11"
    text = subprocess.check_output(["tesseract", "stdin", "stdout", "-l", "eng", "--psm", segmentation],
                                   input=gray, timeout=10, env=dict(os.environ, OMP_THREAD_LIMIT="1") if crash else None).decode()
    return " ".join(text.lower().split())


def check_crash_screen(vm, ppm):
    # Hold right Ctrl throughout both Scroll Lock presses in the guest.
    def key(code, down):
        event = {"type": "key", "data": {"key": {"type": "qcode", "data": code}, "down": down}}
        qmp(vm, "input-send-event", events=[event])
        time.sleep(0.1)

    key("ctrl_r", True)
    for _ in range(2):
        key("scroll_lock", True)
        key("scroll_lock", False)
    key("ctrl_r", False)

    deadline = time.monotonic() + 30
    text = "no 640x480 frame"
    while time.monotonic() < deadline:
        time.sleep(1)
        qmp(vm, "screendump", filename=str(ppm))
        # Require a full raw VGA frame and the entire stop code on the same screen.
        frame = ppm.read_bytes()
        header = b"P6\n640 480\n255\n"
        if not frame.startswith(header) or len(frame) != len(header) + 640 * 480 * 3:
            continue
        text = read_screen(ppm, crash=True)
        # Tesseract reads some VGA zeroes as O. Keep the exact digit count.
        if ("manually generated the crashdump" in text and "technical information" in text
                and re.search(r"\bstop\s*:\s*[0o]x[0o]{6}e2\b", text)):
            print("Visible STOP 0x000000E2 at 640x480", flush=True)
            return
    raise RuntimeError(f"Expected visible STOP 0x000000E2, last OCR was {text!r}")


def exercise(vm, work, no_vga, crash_screen=False, cirrus=False, high_vga=False):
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
    if high_vga or ((crash_screen or cirrus) and (pitch, width, height) == (0, 0, 0)):
        # Planar VGA must not publish even a partial VBE table.
        if any(read_words(segment << 4, 256)):
            raise RuntimeError("Partially withdrawn VBE tables")
        if not crash_screen and size != (640, 480):
            raise RuntimeError(f"Expected a 640x480 VGA desktop, got {size}")
        print(f"wpeinit succeeded, INT 10h at {address}, no linear VBE mode, screen {size}", flush=True)
    elif size != (width, height) or pitch < width * 4:
        raise RuntimeError(f"VBE {width}x{height}, pitch {pitch}, screen {size}")
    else:
        print(f"wpeinit succeeded, INT 10h at {address}, {width}x{height}, pitch {pitch}", flush=True)

    # Crash rendering is independent of the desktop. Even a guest with a
    # stuck boot logo may have an initialized keyboard and working BOOTVID.
    if crash_screen:
        check_crash_screen(vm, ppm)
        return address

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
    if args.crash_screen:
        enable_crash_test(work)
    if args.cirrus:
        # The opt-in belongs only to the test VM. Keep the input disk intact.
        ini = work / "UefiSeven.ini"
        ini.write_bytes(b"[config]\r\nskiperrors=1\r\nlogfile=1\r\nlegacy_vga=1\r\n")
        subprocess.run(["mcopy", "-o", "-i", f"{disk}@@1M", ini, "::/EFI/Boot/UefiSeven.ini"], check=True)
    video = ["-vga", "cirrus" if args.cirrus else "std"]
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
            address = exercise(vm, work, args.no_vga, args.crash_screen, args.cirrus, args.high_vga)
            if args.high_vga:
                bars = [r["address"] for bus in qmp(vm, "query-pci") for dev in bus["devices"]
                        if dev["class_info"]["class"] == 0x0300 for r in dev["regions"]
                        if r["bar"] == 0 and r.get("mem_type_64")]
                if len(bars) != 1 or bars[0] < 1 << 32:
                    raise RuntimeError(f"Expected 64-bit VGA BAR 0 at or above 4 GiB, got {bars!r}")
                print(f"VGA BAR 0 at {bars[0]:#x}", flush=True)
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
    if args.cirrus:
        expected.append("Mode 12h candidate: Cirrus CL-GD5446")
    if args.high_vga:
        expected.extend(["Offering planar VGA only", "Mode 12h candidate: QEMU DISPI"])
        if not re.search(rf"FrameBufferBase = {bars[0]:x}\s", data, re.IGNORECASE):
            raise RuntimeError("GOP address in the EFI log does not match VGA BAR 0")
    for line in expected:
        if line.lower() not in data.lower():
            raise RuntimeError(f"Missing {line!r} from UefiSeven.log\n{data[-800:]}")
    result = "stop screen" if args.crash_screen else "Notepad display"
    print(f"UefiSeven and WinPE {result} passed" + (" with Secure Boot" if args.secure_boot else ""))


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
    video.add_argument("--cirrus", action="store_true", help="opt in to legacy VGA on the emulated CL-GD5446")
    video.add_argument("--high-vga", action="store_true",
                       help="require the 64-bit BAR variant of QEMU standard VGA and planar output")
    parser.add_argument("--crash-screen", action="store_true",
                        help="test a guest stop after wpeinit and verify visible 0xE2 (python3-hivex, wimtools)")
    args = parser.parse_args()
    if args.code is None:
        args.code = ovmf / ("OVMF_CODE_4M.secboot.fd" if args.secure_boot else "OVMF_CODE_4M.fd")
    if args.secure_boot and args.vars == ovmf / "OVMF_VARS_4M.fd":
        parser.error("supply pre-enrolled --vars for --secure-boot")
    if args.screenshot.exists():
        parser.error("choose a new screenshot path")
    with tempfile.TemporaryDirectory() as tmp:
        run(args, Path(tmp).resolve())
