#!/usr/bin/env python3
"""Test UefiSeven with Notepad on a disposable WinPE VM."""
import argparse
import mmap
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from handler_image import ENTRY, IMAGE_RECORD, RECORD_MODE, RECORD_POINTER, RECORD_SUM, RECORD_VGA  # noqa: E402
from vm import add_arguments, select  # noqa: E402
from vm.base import CHOOSE_DISPLAY, HIGH_FRAMEBUFFER, HIGH_VGA, NO_VGA, READ_MEMORY, SECURE_BOOT, VGA, Machine  # noqa: E402
from vm.screen import read_screen, screen_size  # noqa: E402

MEMORY_MB = 1536


def copied_video_modes(vm, work, vectors):
    # Windows runs the handler on its own copy of low memory, so the byte at
    # physical 0x449 never changes. Find the copy by the interrupt vectors at
    # its start. Skip the first megabyte: reading planar video memory has
    # side effects.
    ram = work / "ram"
    vm.save_memory(ram, 1 << 20, (MEMORY_MB - 1) << 20)
    with ram.open("rb") as stream, mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
        ram.unlink()
        return [data[match.start() + 0x449] for match in re.finditer(re.escape(vectors), data)]


def exercise(vm, work, no_vga, high_vga=False):
    ppm = work / "screen.ppm"

    def fail(message):
        vm.screenshot(ppm)
        raise RuntimeError(message)

    if not vm.wait_serial(re.compile(rb"UEFISEVEN_WPEINIT_0\s").search, 300):
        if not vm.running():
            raise RuntimeError("The virtual machine turned itself off during startup")
        fail("Missing successful wpeinit marker on COM1")

    offset, segment = vm.read_words(0x40, 2)
    if offset != ENTRY or not segment:
        fail(f"Unexpected INT 10h handler at {segment:04X}:{offset:04X}")
    address = f"{segment:04X}:{offset:04X}"
    # The handler reads the display record through the pointer in its image.
    # It names the handler's reserved page, or 0040:00F0 if the handler had to
    # go to the video ROM area. What else is at 0040:00F0 says nothing here:
    # the firmware may leave any bytes there. test_handoff.c checks that they
    # are not touched.
    image = segment << 4
    record_offset, record_segment = vm.read_words(image + RECORD_POINTER, 2)
    location = (record_segment << 4) + record_offset
    if location != (0x4f0 if image == 0xc0000 else image + IMAGE_RECORD):
        fail(f"Unexpected display record at {record_segment:04X}:{record_offset:04X}")
    # With Windows running, the record must be intact. It offers the linear
    # mode below 4 GiB, and says whether the card has VGA registers. Compare
    # its pitch and resolution to the actual scanout after the Windows loader
    # has had a chance to switch.
    record = vm.read_words(location, 8)
    width, height, pitch = record[:3]
    flags = (0 if high_vga else RECORD_MODE) | (0 if no_vga else RECORD_VGA)
    if (sum(struct.pack("<8H", *record)) & 255 != RECORD_SUM or
            record[6] & (RECORD_MODE | RECORD_VGA) != flags):
        fail(f"Display record at {location:#x}: " + struct.pack("<8H", *record).hex())
    vm.screenshot(ppm)
    size = screen_size(ppm)
    if high_vga:
        # No linear mode may be described. Windows must have switched to mode
        # 12h through the handler, which notes that in the copy it works on.
        modes = copied_video_modes(vm, work, struct.pack("<512H", *vm.read_words(0, 512)))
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
            vm.screenshot(ppm)
            text = read_screen(ppm, compact=size == (640, 480))
            if all(label in text for label in labels):
                print(text, flush=True)
                return
            time.sleep(1)
        raise RuntimeError(f"Expected {labels!r}, last OCR was {text!r}")

    expect("wpeinit returned")
    vm.type_text("notepad\n")
    # Active title bars use a blue gradient that can hide the title from
    # OCR. Check the menu now, then read the inactive title behind Find.
    expect("file edit format", "view help")
    vm.type_text("efi only")
    vm.press("ctrl", "f")
    expect("notepad", "efi only", "match case")
    return address


def run(args, backend, work):
    disk = work / "pe.img"
    shutil.copyfile(args.disk, disk)
    log = ["mtype", "-i", f"{disk}@@1M", "::/EFI/Boot/UefiSeven.log"]
    if subprocess.run(log, capture_output=True).returncode == 0:
        raise ValueError("Use a fresh disk without an old UefiSeven.log")
    machine = Machine(disk, memory_mb=MEMORY_MB, display=NO_VGA if args.no_vga else HIGH_VGA if args.high_vga else VGA,
                      code=args.code, vars=args.vars and shutil.copyfile(args.vars, work / "vars.fd"),
                      secure_boot=args.secure_boot)
    try:
        with backend(machine, work) as vm:
            address = exercise(vm, work, args.no_vga, args.high_vga)
            if args.high_vga:
                bar = vm.framebuffer_address()
    finally:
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
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disk", type=Path, help="fresh disk built by create_pe31.py")
    parser.add_argument("--screenshot", type=Path, required=True, help="new PPM file for the last screen")
    parser.add_argument("--secure-boot", action="store_true", help="require SecureBoot=1 and pre-enrolled --vars")
    add_arguments(parser)
    video = parser.add_mutually_exclusive_group()
    video.add_argument("--no-vga", action="store_true", help="use a display without VGA registers and option ROM")
    video.add_argument("--high-vga", action="store_true",
                       help="framebuffer above 4 GiB, see README.md")
    args = parser.parse_args()
    if args.secure_boot and not args.vars:
        parser.error("supply pre-enrolled --vars for --secure-boot")
    if args.screenshot.exists():
        parser.error("choose a new screenshot path")
    needs = {READ_MEMORY}
    if args.no_vga:
        needs.add(CHOOSE_DISPLAY)
    if args.high_vga:
        needs.add(HIGH_FRAMEBUFFER)
    if args.secure_boot:
        needs.add(SECURE_BOOT)
    backend = select(args, needs)
    with tempfile.TemporaryDirectory() as tmp:
        run(args, backend, Path(tmp).resolve())
