#!/usr/bin/env python3
"""Assumption test: the Windows 7 loader retries ExitBootServices().

Claim: if the firmware's memory map changes during the first
ExitBootServices() call, winload.efi fetches the map again, calls
ExitBootServices() a second time and Windows then starts normally.

The test boots the WinPE 3.1 disk from create_pe31.py with a probe in front
of UefiSeven. On a private copy of the disk the boot chain becomes

    EFI/Boot/bootx64.efi         probe (build_probe.sh)
    EFI/Boot/chain.efi           UefiSeven, was bootx64.efi
    EFI/Boot/chain.original.efi  Microsoft boot manager, was bootx64.original.efi

The probe allocates a page from a "before ExitBootServices" notification
and reports each ExitBootServices() call on COM1.

The firmware must signal EFI_EVENT_GROUP_BEFORE_EXIT_BOOT_SERVICES (UEFI 2.9).
EDK II's DXE core does so from edk2-stable202302 on: its DxeMain.c has the
call at that tag and lacks it at edk2-stable202211. Older OVMF builds give
INCONCLUSIVE. The probe is unsigned, so Secure Boot must be off.

The last output line is the verdict. Exit status: 0 CONFIRMED, 3 REFUTED,
4 INCONCLUSIVE, 77 skipped because the hypervisor cannot do what the test
needs. Any other status is a failure of the test itself.
"""
import argparse
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from vm import add_arguments, select  # noqa: E402
from vm.base import Machine  # noqa: E402
from vm.screen import read_screen  # noqa: E402

CONFIRMED, REFUTED, INCONCLUSIVE = "CONFIRMED", "REFUTED", "INCONCLUSIVE"
EXIT_STATUS = {CONFIRMED: 0, REFUTED: 3, INCONCLUSIVE: 4}
WPEINIT = re.compile(rb"UEFISEVEN_WPEINIT_0\s")
FIRED = re.compile(rb"PROBE_BEFORE_EBS_FIRED 1 alloc=0x([0-9A-F]+)\r")
CALL = re.compile(rb"PROBE_EBS_CALL (\d+) status=0x([0-9A-F]+)\r")
MARKER = re.compile(rb"(?:PROBE_[A-Z_]+|UEFISEVEN_WPEINIT_\d+)[^\r\n]*")


def calls(serial):
    """ExitBootServices() statuses in call order. Zero is EFI_SUCCESS."""
    found = [(int(n), int(status, 16)) for n, status in CALL.findall(serial)]
    if [n for n, _ in found] != list(range(1, len(found) + 1)):
        raise RuntimeError(f"ExitBootServices reports out of order: {found!r}")
    return [status for _, status in found]


def settled(serial):
    """True once waiting longer cannot change the verdict."""
    statuses = calls(serial)
    return bool(WPEINIT.search(serial) or statuses[:1] == [0] or b"PROBE_NEXT_RETURNED" in serial)


def judge(serial):
    statuses = calls(serial)
    fired = FIRED.search(serial)
    if b"PROBE_START" not in serial:
        return INCONCLUSIVE, "the probe did not run"
    if not statuses:
        entered = b"PROBE_EBS_ENTER 1 " in serial
        return INCONCLUSIVE, ("the first ExitBootServices() call never returned" if entered else
                              "nothing called ExitBootServices()")
    if not fired:
        return INCONCLUSIVE, ("the before-ExitBootServices notification never fired. "
                              "The firmware predates UEFI 2.9 (EDK II before edk2-stable202302)")
    if int(fired[1], 16):
        return INCONCLUSIVE, f"the notification could not allocate a page (status {int(fired[1], 16):#x})"
    if statuses[:1] == [0]:
        return INCONCLUSIVE, "the first ExitBootServices() call succeeded although the map changed"
    first = f"{statuses[0]:#x}"
    retried = 0 in statuses[1:]
    started = bool(WPEINIT.search(serial))
    if retried and started:
        return CONFIRMED, (f"call 1 failed ({first}), call {statuses.index(0) + 1} succeeded "
                           "and wpeinit returned 0")
    if retried:
        return REFUTED, f"call 1 failed ({first}) and a later call succeeded, but wpeinit never reported success"
    return REFUTED, f"call 1 failed ({first}) and no later call succeeded ({len(statuses)} calls returned)"


def insert_probe(disk, probe):
    partition = f"{disk}@@1M"
    for old, new in (("bootx64.efi", "chain.efi"), ("bootx64.original.efi", "chain.original.efi")):
        subprocess.run(["mren", "-i", partition, f"::/EFI/Boot/{old}", f"::/EFI/Boot/{new}"], check=True)
    subprocess.run(["mcopy", "-i", partition, probe, "::/EFI/Boot/bootx64.efi"], check=True)


def run(args, backend, work):
    disk = work / "pe.img"
    shutil.copyfile(args.disk, disk)
    insert_probe(disk, args.probe)
    machine = Machine(disk, code=args.code, vars=args.vars and shutil.copyfile(args.vars, work / "vars.fd"))
    ppm = work / "screen.ppm"
    with backend(machine, work) as vm:
        vm.wait_serial(settled, args.timeout)
        if vm.running():
            vm.screenshot(ppm)
    serial = vm.serial()
    verdict, reason = judge(serial)

    for line in MARKER.findall(serial):
        print(line.decode("ascii", "replace"))
    if ppm.exists():
        if args.screenshot:
            with args.screenshot.open("xb") as output:
                output.write(ppm.read_bytes())
        if verdict != CONFIRMED:
            try:
                screen = read_screen(ppm, crop=None)
            except (OSError, subprocess.SubprocessError) as error:
                screen = f"(not readable: {error})"
            print(f"Screen text: {screen}")
    if verdict != CONFIRMED:
        log = subprocess.run(["mtype", "-i", f"{disk}@@1M", "::/EFI/Boot/UefiSeven.log"],
                             capture_output=True, text=True)
        print("UefiSeven.log tail:\n" + log.stdout[-800:] if log.returncode == 0 else "No UefiSeven.log on the disk")
    print(f"VERDICT: {verdict} - {reason}")
    return EXIT_STATUS[verdict]


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("disk", type=Path, help="fresh disk built by create_pe31.py")
    parser.add_argument("--probe", type=Path, required=True, help="probe built by build_probe.sh")
    parser.add_argument("--screenshot", type=Path, help="new PPM file for the last screen")
    add_arguments(parser)
    parser.add_argument("--timeout", type=int, default=300, help="seconds to wait for WinPE")
    args = parser.parse_args()
    for path in (args.disk, args.probe, args.code, args.vars):
        if path and not path.is_file():
            parser.error(f"missing file: {path}")
    if args.screenshot and args.screenshot.exists():
        parser.error("choose a new screenshot path")
    for tool in ("mren", "mcopy", "mtype"):
        if not shutil.which(tool):
            parser.error(f"missing tool: {tool}")
    backend = select(args)
    with tempfile.TemporaryDirectory() as tmp:
        sys.exit(run(args, backend, Path(tmp).resolve()))
