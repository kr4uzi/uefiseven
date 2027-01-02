#!/usr/bin/env python3
"""Start the built X64 application on real firmware, without Windows, and check
what becomes of the INT 10h handler.

Every case creates the situation that it is about and then checks it without
UefiSeven. Only after that does UefiSeven run, on a new machine of the same
kind. No case answers a prompt in UefiSeven.ini: in these situations UefiSeven
has nothing to ask, so a prompt is a failure."""
import argparse
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests"))
from handler_image import ENTRY, RECORD_MODE, RECORD_POINTER, RECORD_SUM  # noqa: E402
from vm import SKIPPED, add_arguments, select  # noqa: E402
from vm.base import CHIPSETS, CHOOSE_CHIPSET, CHOOSE_DISPLAY, OTHER_VGA, READ_MEMORY, VGA, Machine  # noqa: E402

# Situations. No firmware with a real CSM is at hand. An OVMF that brings its
# own handler (QemuVideoDxe) stands for it: there is a handler, and the
# firmware holds page zero, where the vector is. See docs/csm.md for the limits.
FIRMWARE = "firmware with its own handler, which holds page zero (stands for a CSM)"
PROGRAM = "a handler of another program, and page zero is free"
NONE = "no handler, and page zero is free"

# The other program is a script for the UEFI shell. F000:F065 is where a PC
# BIOS has its handler. Nothing calls it here.
PROGRAM_VECTOR = (0xf065, 0xf000)
SCRIPT = "mm 0x40 0xF000F065 -w 4 -MEM -n\r\nfs0:\\test\\bootx64.efi\r\n"
PLACEHOLDER = re.compile(rb"PLACEHOLDER: page zero is (free|held)\r")
FOLDER = {FIRMWARE: "EFI/BOOT", PROGRAM: "test", NONE: "EFI/BOOT"}


class WrongFirmware(Exception):
    """The situation is not the one that the case needs. Says nothing about UefiSeven."""


class Failed(Exception):
    """UefiSeven did not do what the case expects."""


def machine(args, work, situation, files):
    """A machine in this situation that starts BOOTX64.EFI, one of the files."""
    tree = work / "tree"
    folder = tree / FOLDER[situation]
    folder.mkdir(parents=True)
    for name, data in files.items():
        (folder / name).write_bytes(data)
    if situation == PROGRAM:
        # Without a loader in EFI/BOOT the firmware starts its UEFI shell.
        (tree / "startup.nsh").write_text(SCRIPT, newline="")
    disk = work / "boot.img"
    with disk.open("xb") as f:
        f.truncate(64 << 20)
    subprocess.run(["mformat", "-i", disk, "-F", "::"], check=True)
    subprocess.run(["mcopy", "-s", "-i", disk, *tree.iterdir(), "::/"], check=True)
    return Machine(disk, memory_mb=512, chipset=args.chipset, code=args.code,
                   display=VGA if situation == FIRMWARE or args.firmware_handler == "absent" else OTHER_VGA,
                   vars=args.vars and shutil.copyfile(args.vars, work / "vars.fd"))


def check_situation(vm, situation):
    """Look at what UefiSeven would find, with the placeholder in its place."""
    if not vm.wait_serial(PLACEHOLDER.search, 90):
        raise WrongFirmware("It did not start the placeholder for UefiSeven")
    page = PLACEHOLDER.search(vm.serial())[1].decode()
    offset, segment = vector = vm.read_words(0x40, 2)
    # Memory without a handler is filled with one value.
    code = vm.read_words((segment << 4) + offset, 4)
    found = {FIRMWARE: vector != (0, 0) and len(set(code)) > 1 and page == "held",
             PROGRAM: vector == PROGRAM_VECTOR and page == "free",
             NONE: vector == (0, 0) and page == "free"}
    report = f"INT 10h vector {segment:04X}:{offset:04X}, page zero {page}"
    if not found[situation]:
        raise WrongFirmware(f"Needed: {situation}. Found without UefiSeven: {report}")
    print(f"Situation confirmed: {situation} ({report})", flush=True)


def check_kept(log):
    if "Preserving existing Int10h handler" not in log:
        raise Failed("The log does not say that the handler of the firmware was kept")
    if re.search("CanWriteAtAddress:|Int10h IVT entry modified|EnsureMemoryLock:", log):
        raise Failed("Attempted to replace a firmware-owned handler")
    if not re.search("Unable to load '.*bootx64[.]original[.]efi'.*Not Found", log, re.I):
        raise Failed("The log does not say that there is no boot manager to start")


def check_installed(vm, image):
    """Check guest memory while the boot manager runs. Return a line for the log."""
    offset, segment = vm.read_words(0x40, 2)
    address = f"{segment:04X}:{offset:04X}"
    base = segment << 4
    # The code there must come from this UefiSeven.efi.
    if offset != ENTRY or struct.pack("<128H", *vm.read_words(base + ENTRY, 128)) not in image:
        raise Failed(f"The INT 10h vector {address} does not lead to the handler of UefiSeven")
    record_offset, record_segment = vm.read_words(base + RECORD_POINTER, 2)
    record = struct.pack("<8H", *vm.read_words((record_segment << 4) + record_offset, 8))
    if sum(record) & 255 != RECORD_SUM or not record[12] & RECORD_MODE:
        raise Failed("The handler has no display mode to offer, its record is " + record.hex())
    return f"Int10h IVT entry modified to point at {address}"


# Name: situation, settings, and whether the handler must be UefiSeven's in the end.
CASES = {
    "csm-like-handler": (FIRMWARE, {}, False),
    # The setting cannot help here: UefiSeven never writes to a page zero that
    # the firmware holds, see docs/page-zero.md.
    "csm-like-handler-replace": (FIRMWARE, {"replace_existing_handler": "1"}, False),
    "program-handler-replace": (PROGRAM, {"replace_existing_handler": "1"}, True),
    "no-handler": (NONE, {}, True),
}


def run(args, backend, name, work):
    situation, settings, installed = CASES[name]
    placeholder = work / "placeholder.efi"
    subprocess.run(["nasm", "-f", "bin", "-o", placeholder, Path(__file__).with_name("placeholder.asm")], check=True)
    for folder in ("without", "with"):
        (work / folder).mkdir()
    with backend(machine(args, work / "without", situation, {"BOOTX64.EFI": placeholder.read_bytes()}),
                 work / "without") as vm:
        check_situation(vm, situation)

    ini = (ROOT / "UefiSeven.ini").read_text()
    for setting, value in {"logfile": "1", **settings}.items():
        ini, count = re.subn(f"^{setting}=.*", f"{setting}={value}", ini, flags=re.M)
        if count != 1:
            raise ValueError(f"{setting} is not in UefiSeven.ini")
    image = args.image.read_bytes()
    files = {"BOOTX64.EFI": image, "UefiSeven.ini": ini.encode()}
    if installed:
        # UefiSeven takes its handler away when the boot manager ends, and
        # the placeholder never does. The other cases have no boot manager.
        files["BOOTX64.original.efi"] = placeholder.read_bytes()
    target = machine(args, work / "with", situation, files)
    with backend(target, work / "with") as vm:
        if not installed:
            # Only saves time: if the console is not on COM1 as well, wait for
            # all of it. The log decides.
            vm.wait_serial(re.compile(rb"The original boot manager for .* failed").search, 60)
        elif vm.wait_serial(PLACEHOLDER.search, 90):
            expected = check_installed(vm, image)
        else:
            expected = None
    log = subprocess.run(["mtype", "-i", target.disk, f"::/{FOLDER[situation]}/UefiSeven.log"], stdout=subprocess.PIPE)
    if log.returncode:
        raise Failed("No UefiSeven.log. The last output on COM1 was:\n" + vm.serial()[-2000:].decode("ascii", "replace"))
    log = log.stdout.decode("ascii", "replace")
    print(log, flush=True)
    if not installed:
        check_kept(log)
    elif not expected:
        raise Failed("UefiSeven did not start the boot manager")
    elif expected not in log or "Preserving existing" in log:
        raise Failed(f"The log does not agree with guest memory: {expected}")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("image", type=Path, help="X64 UefiSeven.efi")
    parser.add_argument("--firmware-handler", choices=("present", "absent"), required=True,
                        help="whether the firmware has an INT 10h handler for the standard display")
    parser.add_argument("--case", action="append", choices=CASES, help="can be repeated (default: all)")
    parser.add_argument("--chipset", choices=CHIPSETS, help="of the virtual machine")
    add_arguments(parser)
    args = parser.parse_args()
    needs = {READ_MEMORY} | ({CHOOSE_CHIPSET} if args.chipset else set())
    names = args.case or list(CASES)
    if args.firmware_handler == "present" and any(CASES[name][0] != FIRMWARE for name in names):
        needs.add(CHOOSE_DISPLAY)
    backend = select(args, needs)
    results = {}
    for name in names:
        print(f"== {name}", flush=True)
        if CASES[name][0] == FIRMWARE and args.firmware_handler == "absent":
            results[name] = "SKIPPED: the case needs firmware with a handler, and --firmware-handler says that this has none"
            continue
        try:
            with tempfile.TemporaryDirectory() as tmp:
                run(args, backend, name, Path(tmp).resolve())
            results[name] = "PASSED"
        except WrongFirmware as error:
            results[name] = f"ERROR: the firmware is not what the case needs. {error}"
        except Failed as error:
            results[name] = f"FAILED: {error}"
    print("== Results")
    for name, result in results.items():
        print(f"{name}: {result}")
    if any(result.startswith(("ERROR", "FAILED")) for result in results.values()):
        sys.exit(1)
    if any(result.startswith("SKIPPED") for result in results.values()):
        sys.exit(SKIPPED)


if __name__ == "__main__":
    main()
