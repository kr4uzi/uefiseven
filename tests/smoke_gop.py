#!/usr/bin/env python3
"""Boot a fresh experimental WinPE disk and check the actual QEMU display."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import time

OWNER = "8fa591c4-dc67-4d6f-8fb3-39dddec3a259"
LOG = "::/EFI/BOOT/UefiSeven.log"


def qmp(vm, command, **args):
    vm.stdin.write(json.dumps({"execute": command, "arguments": args}) + "\n")
    vm.stdin.flush()
    for line in vm.stdout:
        result = json.loads(line)
        if "error" in result:
            raise RuntimeError(result["error"])
        if "return" in result:
            return result["return"]
    raise RuntimeError("QEMU exited before replying")


def screen(vm, ppm, matches, desktop=False):
    # A serial success marker alone also occurs on the stuck Windows logo.
    end = time.monotonic() + 45
    while time.monotonic() < end:
        qmp(vm, "screendump", filename=str(ppm))
        if desktop:
            # Enlarge the small WinPE system font for OCR only. Keep the raw screen as evidence.
            gray = subprocess.check_output([shutil.which("magick") or "convert", ppm,
                                            "-crop", "800x600+112+84", "-sample", "200%",
                                            "-colorspace", "gray", "pgm:-"], timeout=10)
            text = subprocess.check_output(["tesseract", "stdin", "stdout", "--psm", "11"],
                                           input=gray, timeout=10).decode()
        else:
            text = subprocess.check_output(["tesseract", ppm, "stdout", "--psm", "6"],
                                           timeout=10, text=True)
        if matches(" ".join(text.lower().split())):
            print(text, flush=True)
            return
        time.sleep(1)
    raise RuntimeError(f"Expected display output did not appear. Last OCR output was {text!r}")


def press(vm, *keys):
    qmp(vm, "send-key", keys=[{"type": "qcode", "data": k} for k in keys])
    time.sleep(0.2)


def notepad_test(vm, ppm):
    def check(matches):
        screen(vm, ppm, matches, desktop=True)

    check(lambda s: "wpeinit returned" in s and "starting windows" not in s)
    for key in (*"notepad", "ret"):
        press(vm, key)
    check(lambda s: "file edit format" in s and "hello winpe" not in s)
    for key in "hello winpe":
        press(vm, "spc" if key == " " else key)
    check(lambda s: "hello winpe" in s)
    press(vm, "alt", "tab")
    check(lambda s: "wpeinit returned" in s and "hello winpe" not in s)
    press(vm, "alt", "tab")
    check(lambda s: "hello winpe" in s)
    press(vm, "ctrl", "f")
    check(lambda s: "hello winpe" in s and "direction" in s and "cancel" in s)


def exercise(vm, work, notepad):
    if "QMP" not in json.loads(vm.stdout.readline()):
        raise RuntimeError("Missing QEMU greeting")
    qmp(vm, "qmp_capabilities")
    serial = work / "serial"
    ppm = work / "display.ppm"
    deadline = time.monotonic() + 300
    while time.monotonic() < deadline:
        if vm.poll() is not None:
            raise RuntimeError("QEMU exited during startup")
        if re.search(rb"UEFISEVEN_WPEINIT_0\s", serial.read_bytes()):
            break
        time.sleep(1)
    else:
        qmp(vm, "screendump", filename=str(ppm))
        raise RuntimeError(f"WinPE did not initialize. COM1 ends with {serial.read_bytes()[-300:]!r}")

    # INT 10h occupies four bytes at physical 0x40 in the interrupt vector table.
    vector = qmp(vm, "human-monitor-command", **{"command-line": "xp /4bx 0x40"})
    if vector.partition(":")[2].split() != ["0x00"] * 4:
        raise RuntimeError(f"Expected an empty INT 10h vector. Got {vector!r}")
    print("INT 10h vector is zero at wpeinit", flush=True)
    if notepad:
        notepad_test(vm, ppm)
        return
    screen(vm, ppm, lambda s: "system32>" in s and "6.1.7601" not in s and "starting windows" not in s)
    for key in ("v", "e", "r", "ret"):
        press(vm, key)
    screen(vm, ppm, lambda s: "system32>ver" in s and "microsoft windows" in s
           and "6.1.7601" in s and s.count("system32>") >= 2)


def run(args, work):
    ovmf = Path(os.environ.get("OVMF_DIR", "/usr/share/OVMF")).resolve()
    disk = work / "pe.img"
    shutil.copyfile(args.disk, disk)
    partition = f"{disk}@@1M"
    if subprocess.run(["mdir", "-i", partition, LOG], capture_output=True).returncode == 0:
        raise ValueError("Use a fresh disk without a previous UefiSeven log")
    signer = work / "signer.pem"
    subprocess.run(["openssl", "x509", "-inform", "DER", "-in", args.cert, "-out", signer], check=True)
    subprocess.run(["mcopy", "-i", partition, "::/EFI/BOOT/BOOTX64.EFI", work / "boot.efi"], check=True)
    subprocess.run(["sbverify", "--cert", signer, work / "boot.efi"], check=True)
    subprocess.run(["virt-fw-vars", "-i", ovmf / "OVMF_VARS_4M.ms.fd",
                    "--add-db", OWNER, signer, "--secure-boot", "-o", work / "vars.fd"], check=True)

    cmd = ["qemu-system-x86_64", "-machine", "q35,accel=tcg,smm=on", "-cpu", "Nehalem",
           "-m", "1536", "-smp", "2", "-no-reboot", "-nic", "none", "-vga", "std",
           "-global", "driver=cfi.pflash01,property=secure,value=on",
           "-display", "none", "-qmp", "stdio", "-serial", "file:serial", "-serial", "file:com2",
           "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf}/OVMF_CODE_4M.secboot.fd",
           "-drive", "if=pflash,format=raw,file=vars.fd", "-drive", "if=ide,format=raw,file=pe.img"]
    with subprocess.Popen(cmd, cwd=work, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as vm:
        try:
            exercise(vm, work, args.notepad)
        finally:
            if vm.poll() is None:
                try:
                    vm.communicate('{"execute":"quit"}\n', timeout=10)
                except subprocess.TimeoutExpired:
                    vm.kill()
            if args.screenshot and (work / "display.ppm").is_file():
                with args.screenshot.open("xb") as out:
                    out.write((work / "display.ppm").read_bytes())

    log = subprocess.check_output(["mtype", "-i", partition, LOG], text=True)
    for expected in ("SecureBoot=1", "WinPE GOP console SSDT: Success (INT 10h installation disabled)",
                     "Launch: Found the Windows boot manager GUID"):
        if expected not in log:
            raise RuntimeError(f"Missing {expected!r} in UefiSeven log\n{log[-600:]}")
    print("Secure Boot and WinPE GOP display passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disk", type=Path, help="fresh create_pe31.py disk with a GOP helper")
    parser.add_argument("cert", type=Path, help="disposable UefiSeven signing certificate (DER)")
    parser.add_argument("--notepad", action="store_true", help="test a --gop-desktop image with Notepad")
    parser.add_argument("--screenshot", type=Path, help="save the last QEMU screen to a new PPM file")
    args = parser.parse_args()
    if args.screenshot and args.screenshot.exists():
        parser.error("choose a new screenshot path")
    if args.notepad and not (shutil.which("magick") or shutil.which("convert")):
        parser.error("the Notepad screen test requires ImageMagick for OCR scaling")
    with tempfile.TemporaryDirectory() as tmp:
        run(args, Path(tmp).resolve())


if __name__ == "__main__":
    main()
