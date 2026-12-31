#!/usr/bin/env python3
"""Boot a fresh experimental WinPE disk and check the actual QEMU display."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import time

OWNER = "8fa591c4-dc67-4d6f-8fb3-39dddec3a259"
LOG = "::/EFI/BOOT/UefiSeven.log"
NO_VGA = ["-vga", "none", "-device", "bochs-display,id=display0,romfile="]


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


def check_no_vga(vm, high=False):
    # Standard VGA and bochs-display both have PCI ID 1234:1111. Check the
    # model, class and BARs, including any extra adapters behind bridges.
    models = {item["name"]: item["type"] for item in qmp(vm, "qom-list", path="/machine/peripheral")}
    devices = [dev for bus in qmp(vm, "query-pci") for dev in bus["devices"]]
    displays = []
    while devices:
        dev = devices.pop()
        devices.extend(dev.get("pci_bridge", {}).get("devices", []))
        code = dev["class_info"]["class"]
        if code == 0x0001 or code >> 8 == 0x03:
            displays.append((dev["qdev_id"], code, sorted((r["bar"], r["type"]) for r in dev["regions"])))
    bars = [(0, "memory"), (2, "memory")]
    if high:
        bars.append((3, "memory"))  # inert padding BAR in the high fixture
    expected = [("display0", 0x0380, bars)]
    if models.get("display0") != "child<bochs-display>" or displays != expected:
        raise RuntimeError(f"Expected only a ROM-free non-VGA Bochs display. Found {displays!r}")
    print(f"Verified bochs-display, PCI class 0380, memory BARs {[bar for bar, _ in bars]} only, no VGA adapter", flush=True)


def high_framebuffer(vm, minimum_bytes=4):
    # Test fixture only. Firmware must actually assign a 64-bit BAR above
    # 4 GiB and leave it there through WinPE startup.
    devices = [dev for bus in qmp(vm, "query-pci") for dev in bus["devices"]]
    while devices:
        dev = devices.pop()
        devices.extend(dev.get("pci_bridge", {}).get("devices", []))
        if dev["qdev_id"] == "display0":
            [bar] = [r for r in dev["regions"] if r["bar"] == 0]
            if (bar.get("type") != "memory" or not bar.get("mem_type_64")
                    or bar["address"] < 1 << 32 or (bar["address"] & 0xFFFFFFFF) == 0
                    or bar["size"] < minimum_bytes):
                raise RuntimeError(f"Expected a firmware-assigned high 64-bit BAR, got {bar!r}")
            print(f"High framebuffer BAR: 0x{bar['address']:X}, size 0x{bar['size']:X}", flush=True)
            return bar["address"]
    raise RuntimeError("Missing display0")


def quiet_boot(partition, work):
    # Edit only our temporary disk copy. This loader GUID belongs to the
    # pinned AIK EFI BCD. 26000041 is the OS loader's quietboot boolean.
    from create_pe31 import AIK

    path = "efi/microsoft/boot/bcd"
    bcd = work / "bcd"
    subprocess.run(["mcopy", "-i", partition, "::/" + path, bcd], check=True)
    if hashlib.sha256(bcd.read_bytes()).hexdigest() != AIK[path][2]:
        raise ValueError("--quietboot requires the original WinPE 3.1 EFI BCD")
    commands = r"""cd \Objects\{7619dcc9-fafe-11d9-b411-000476eba25f}\Elements
add 26000041
cd 26000041
setval 1
Element
hex:3:01
commit
"""
    subprocess.run(["hivexsh", "-w", bcd], input=commands, text=True, check=True)
    subprocess.run(["mcopy", "-o", "-i", partition, bcd, "::/" + path], check=True)
    print("Enabled quietboot on the disposable WinPE copy", flush=True)


def ppm_size(ppm):
    with ppm.open("rb") as f:
        if f.readline().strip() != b"P6":
            raise RuntimeError("Expected a QEMU P6 screenshot")
        dimensions = tuple(map(int, f.readline().split()))
        if len(dimensions) != 2 or min(dimensions) <= 0:
            raise RuntimeError("Invalid QEMU screenshot dimensions")
        return dimensions


def resolution(value):
    try:
        width, height = map(int, value.lower().split("x"))
        if width <= 0 or height <= 0 or width * height * 4 > 0x7fffffff:
            raise ValueError
        return (width, height)
    except ValueError:
        raise argparse.ArgumentTypeError("Expected WIDTHxHEIGHT") from None


def preferred_mode(work, dimensions):
    # Test-only OVMF platform variable (OvmfPkg/PlatformDxe/PlatformConfig.c).
    # Select the mode in firmware, not in UefiSeven.
    config = work / "resolution.json"
    config.write_text(json.dumps({"version": 2, "variables": [{
        "name": "PlatformConfig", "guid": "7235c51c-0c80-4cab-87ac-3b084a6304b1",
        "attr": 7, "data": struct.pack("<II", *dimensions).hex()
    }]}))
    return ["--set-json", str(config)]


def screen(vm, ppm, matches, desktop=False, expected=None):
    # A serial success marker alone also occurs on the stuck Windows logo.
    end = time.monotonic() + 90
    while time.monotonic() < end:
        qmp(vm, "screendump", filename=str(ppm))
        width, height = ppm_size(ppm)
        if expected and (width, height) != expected:
            raise RuntimeError(f"Display changed to {width}x{height}; expected {expected}")
        if desktop:
            # This WinPE fixture has an 800x600 logical desktop. Crop the
            # centered rendering, or use the whole screen if it is smaller.
            cw, ch = min(width, 800), min(height, 600)
            crop = f"{cw}x{ch}+{(width-cw)//2}+{(height-ch)//2}"
            def desktop_ocr(scaling):
                gray = subprocess.check_output([shutil.which("magick") or "convert", ppm,
                                                "-crop", crop, "+repage", scaling, "1600x1200",
                                                "-colorspace", "gray", "pgm:-"], timeout=10)
                return subprocess.check_output(["tesseract", "stdin", "stdout", "--psm", "11"],
                                               input=gray, timeout=10).decode()

            text = desktop_ocr("-sample")
            # Halftone-reduced glyphs may be easier to recognize after
            # interpolated rather than nearest-neighbor enlargement.
            if (width < 800 or height < 600) and not matches(" ".join(text.lower().split())):
                text = desktop_ocr("-resize")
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


def notepad_test(vm, ppm, expected=None):
    def check(matches):
        screen(vm, ppm, matches, desktop=True, expected=expected)

    # Small, scaled framebuffers can render "w" sufficiently narrow that
    # OCR reads it as "v"; the actual wpeinit result is verified on COM1.
    def prompt(s):
        return re.search(r"[wv]peinit returned", s) is not None
    check(lambda s: prompt(s) and "starting windows" not in s)
    for key in (*"notepad", "ret"):
        press(vm, key)
    check(lambda s: "file edit format" in s and "hello winpe" not in s)
    for key in "hello winpe":
        press(vm, "spc" if key == " " else key)
    check(lambda s: "hello winpe" in s)
    press(vm, "alt", "tab")
    check(lambda s: prompt(s) and "hello winpe" not in s)
    press(vm, "alt", "tab")
    check(lambda s: "hello winpe" in s)
    press(vm, "ctrl", "f")

    # A partial repaint can already show Cancel. Wait for the bottom row
    # and recheck after the boot animation has had time to overwrite it.
    def find_dialog(s):
        return all(label in s for label in ("hello winpe", "direction", "cancel", "match case"))

    check(find_dialog)
    time.sleep(3)
    check(find_dialog)


def exercise(vm, work, notepad, no_vga, high=False, expected=None):
    if "QMP" not in json.loads(vm.stdout.readline()):
        raise RuntimeError("Missing QEMU greeting")
    qmp(vm, "qmp_capabilities")
    if no_vga:
        check_no_vga(vm, high)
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
    minimum = expected[0] * expected[1] * 4 if expected else 4
    base = high_framebuffer(vm, minimum) if high else None
    if notepad:
        notepad_test(vm, ppm, expected)
        if high and high_framebuffer(vm, minimum) != base:
            raise RuntimeError("Framebuffer BAR moved during desktop rendering")
        return base
    # OCR sometimes inserts spaces inside narrow console glyphs.
    def compact(s):
        return re.sub(r"\s+", "", s)
    screen(vm, ppm, lambda s: "system32>" in compact(s) and "6.1.7601" not in compact(s)
           and "starting windows" not in s, expected=expected)
    for key in ("v", "e", "r", "ret"):
        press(vm, key)
    screen(vm, ppm, lambda s: "system32>ver" in compact(s) and "microsoftwindows" in compact(s)
           and "6.1.7601" in compact(s) and compact(s).count("system32>") >= 2, expected=expected)
    if high and high_framebuffer(vm, minimum) != base:
        raise RuntimeError("Framebuffer BAR moved during console rendering")
    return base


def run(args, work):
    ovmf = Path(os.environ.get("OVMF_DIR", "/usr/share/OVMF")).resolve()
    disk = work / "pe.img"
    shutil.copyfile(args.disk, disk)
    partition = f"{disk}@@1M"
    if subprocess.run(["mdir", "-i", partition, LOG], capture_output=True).returncode == 0:
        raise ValueError("Use a fresh disk without a previous UefiSeven log")
    if args.quietboot:
        quiet_boot(partition, work)
    signer = work / "signer.pem"
    subprocess.run(["openssl", "x509", "-inform", "DER", "-in", args.cert, "-out", signer], check=True)
    subprocess.run(["mcopy", "-i", partition, "::/EFI/BOOT/BOOTX64.EFI", work / "boot.efi"], check=True)
    subprocess.run(["sbverify", "--cert", signer, work / "boot.efi"], check=True)
    dimensions = args.resolution
    options = preferred_mode(work, dimensions) if dimensions else []
    subprocess.run(["virt-fw-vars", "-i", ovmf / "OVMF_VARS_4M.ms.fd",
                    "--add-db", OWNER, signer, "--secure-boot", *options, "-o", work / "vars.fd"], check=True)

    video = NO_VGA if args.no_vga else ["-vga", "std"]
    if args.high_framebuffer:
        video = [*video, "-fw_cfg", "name=opt/ovmf/X-PciMmio64Mb,string=64",
                 "-device", "pci-testdev,membar=32M"]
    cmd = ["qemu-system-x86_64", "-machine", "q35,accel=tcg,smm=on", "-cpu", "Nehalem",
           "-m", "1536", "-smp", "2", "-no-reboot", "-nic", "none", *video,
           "-global", "driver=cfi.pflash01,property=secure,value=on",
           "-display", "none", "-qmp", "stdio", "-serial", "file:serial", "-serial", "file:com2",
           "-drive", f"if=pflash,format=raw,readonly=on,file={ovmf}/OVMF_CODE_4M.secboot.fd",
           "-drive", "if=pflash,format=raw,file=vars.fd", "-drive", "if=ide,format=raw,file=pe.img"]
    with subprocess.Popen(cmd, cwd=work, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as vm:
        try:
            base = exercise(vm, work, args.notepad, args.no_vga, args.high_framebuffer, dimensions)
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
    # Verify the firmware-selected mode reached the actual display and
    # was maintained through the Windows rendering exercise.
    width = re.search(r"HorizontalResolution = (\d+)", log)
    height = re.search(r"VerticalResolution = (\d+)", log)
    if width is None or height is None:
        raise RuntimeError("Missing GOP geometry in firmware log")
    mode = (int(width[1]), int(height[1]))
    if mode != ppm_size(work / "display.ppm") or (dimensions and mode != dimensions):
        raise RuntimeError(f"Firmware GOP mode {mode} differs from the tested screen or requested mode")
    print(f"Verified preserved GOP mode {mode[0]}x{mode[1]}", flush=True)
    if args.high_framebuffer:
        match = re.search(r"FrameBufferBase = ([0-9a-fA-F]+)", log)
        if match is None or int(match[1], 16) != base:
            raise RuntimeError("Firmware GOP address did not match the high PCI BAR")
        print(f"Verified EFI GOP and live PCI BAR at 0x{base:X}")
    print("Secure Boot and WinPE GOP display passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("disk", type=Path, help="fresh create_pe31.py disk with a GOP helper")
    parser.add_argument("cert", type=Path, help="disposable UefiSeven signing certificate (DER)")
    parser.add_argument("--notepad", action="store_true", help="test a --gop-desktop image with Notepad")
    parser.add_argument("--no-vga", action="store_true", help="use only a non-VGA Bochs display without a video ROM")
    parser.add_argument("--high-framebuffer", action="store_true", help="require the no-VGA fixture with firmware-assigned VRAM above 4 GiB")
    parser.add_argument("--resolution", type=resolution, help="set and verify the OVMF preferred GOP mode (WIDTHxHEIGHT)")
    parser.add_argument("--quietboot", action="store_true", help="suppress the boot animation on the temporary disk")
    parser.add_argument("--screenshot", type=Path, help="save the last QEMU screen to a new PPM file")
    args = parser.parse_args()
    if args.high_framebuffer and not args.no_vga:
        parser.error("--high-framebuffer requires --no-vga")
    if args.quietboot and not shutil.which("hivexsh"):
        parser.error("--quietboot requires hivexsh (libhivex-bin)")
    if args.screenshot and args.screenshot.exists():
        parser.error("choose a new screenshot path")
    if args.notepad and not (shutil.which("magick") or shutil.which("convert")):
        parser.error("the Notepad screen test requires ImageMagick for OCR scaling")
    with tempfile.TemporaryDirectory() as tmp:
        run(args, Path(tmp).resolve())


if __name__ == "__main__":
    main()
