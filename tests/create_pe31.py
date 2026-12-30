#!/usr/bin/env python3
"""Create a disposable x64 UEFI WinPE 3.1 disk for testing UefiSeven."""
import argparse
import hashlib
from http.client import IncompleteRead
import os
import shutil
import struct
import subprocess
import tempfile
import urllib.request
from pathlib import Path

# English Windows 7 SP1 AIK Supplement, Microsoft Download Center 5188.
ISO = ("https://download.microsoft.com/download/0/4/c/04c805cc-4c04-4d76-be80-7d67b951cf73/"
       "waik_supplement_en-us.iso")
ISO_SIZE = 1353234432
# ISO byte offset, size and SHA-256. The EFI BCD differs from the BIOS BCD.
AIK = {
    "sources/boot.wim": (1548288, 135464046, "ba089d1c75c626a171d6d47fcf58884f842106ebf30d9d8464b87a7534943c6c"),
    "boot/boot.sdi": (450936832, 3170304, "cd2c00ce027687ce4a8bdc967f26a8ab82f651c9becd703658ba282ec49702bd"),
    "efi/microsoft/boot/bcd": (1352972288, 262144, "8defff7f35c7a0beffba713070e4d7c8ba1da644014f0775461ea20539a0108a"),
    "efi/microsoft/boot/fonts/wgl4_boot.ttf": (983107584, 47452, "9ab081731e46db6cf1248669db7d6b09e9178b61b552a6a2287ca4202c83da2b"),
}
MSU = ("https://catalog.s.download.windowsupdate.com/d/msdownload/update/software/secu/2026/01/"
       "windows6.1-kb5073695-x64_443453044a10fa075790bd7f2acc6e112bfe0bbb.msu")
MSU_SHA256 = "0e7d6a4779da30c416c29aa3ed8668cc8ecb4420b82718fde6b5f05590789344"
# KB5073695 _manifest_.cix.xml, PA30 chain to amd64 bootmgfw.efi 6.1.7601.27515.
DELTAS = (
    ("402", "509547f5d1ceb89c7b934351e3dec17c8b76c18c912dba39391a3c54ca6292d4"),  # winload.efi
    ("404", "bcc5486da67dec602746db58e6324db3c5c0103b5c5fa168de04dedfee677109"),  # bootmgr.efi
    ("405", "0b04ccd7d518d8bb81429f4468781bd53edd3a0d4a269a4759f6138004c5d626"),  # bootmgfw.efi
)


def fetch(cache, name, url, size, digest, offset=None, iso_size=None):
    path = cache / name
    if path.is_file() and path.stat().st_size == size:
        with path.open("rb") as f:
            if hashlib.file_digest(f, "sha256").hexdigest() == digest:
                return path

    request = urllib.request.Request(url)
    if offset is not None:
        span = f"{offset}-{offset + size - 1}"
        request.add_header("Range", f"bytes={span}")
        request.add_header("Accept-Encoding", "identity")
    print(f"Downloading {name} from Microsoft", flush=True)
    with tempfile.TemporaryDirectory(dir=cache) as tmp:
        part = Path(tmp) / name
        # A large transfer can end at EOF without urllib reporting an error.
        # Retry interrupted downloads only. Never accept partial files or retry a bad digest.
        for attempt in range(3):
            try:
                with urllib.request.urlopen(request, timeout=120) as response, part.open("wb") as f:
                    if offset is not None and (response.status != 206 or response.geturl() != url or
                                              response.headers.get("Content-Range") != f"bytes {span}/{iso_size}"):
                        raise ValueError(f"{name}: expected ISO byte range {span}")
                    if offset is None and response.status != 200:
                        raise ValueError(f"{name}: expected the complete file")
                    while block := response.read(1024 * 1024):
                        if f.tell() + len(block) > size:
                            raise ValueError(f"{name}: oversized response")
                        f.write(block)
                if part.stat().st_size != size:
                    raise EOFError(f"{name}: received {part.stat().st_size} of {size} bytes")
                break
            except (EOFError, IncompleteRead, ConnectionError, TimeoutError) as error:
                if attempt == 2:
                    raise
                print(f"Retrying {name} after interrupted download ({error})", flush=True)
        with part.open("rb") as f:
            if hashlib.file_digest(f, "sha256").hexdigest() != digest:
                raise ValueError(f"{name}: SHA-256 mismatch")
        part.replace(path)
    return path


def boot_manager(cache, work):
    msu = fetch(cache, "KB5073695.msu", MSU, 446482312, MSU_SHA256)
    cab = "Windows6.1-KB5073695-x64.cab"
    subprocess.run(["cabextract", "-q", "-F", cab, "-d", work, msu], check=True)
    subprocess.run(["cabextract", "-q", "-F", "40[245]", "-d", work, work / cab], check=True)
    source = work / "empty"
    source.touch()
    for number, digest in DELTAS:
        result = work / f"{number}.efi"
        subprocess.run(["ms-delta", "apply", "--format", "pa30", "--source", source,
                        "--delta", work / number, "--output", result, "--expected-sha256", digest],
                       check=True)
        source = result
    return source


def stage(cache, work, shim, powershell):
    root = work / "media"
    for name, (offset, size, digest) in AIK.items():
        target = root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(fetch(cache, target.name, ISO, size, digest, offset, ISO_SIZE), target)

    loader = boot_manager(cache, work)
    boot = root / "efi/boot"
    boot.mkdir()
    shutil.copyfile(loader, root / "efi/microsoft/boot/bootmgfw.efi")
    shutil.copyfile(loader, boot / "bootx64.original.efi")
    shutil.copyfile(shim, boot / "bootx64.efi")
    (boot / "UefiSeven.ini").write_bytes(b"[config]\r\nskiperrors=1\r\nlogfile=1\r\n")

    # Update a private copy only. Keep WinPE's stock display drivers and kernel.
    # WinPE 3.1 may leave the emulated UART unbound even after wpeinit.
    commands = ["add startnet.cmd /Windows/System32/startnet.cmd",
                f"add {loader.name} /Windows/Boot/EFI/bootmgfw.efi"]
    start = ["@echo off", "wpeinit", "set PE_RC=%errorlevel%",
             r"drvload %SystemRoot%\inf\msports.inf >nul"]
    if powershell:
        from pe31_mok import runtime
        runtime.build(work / "ps2", cache / "ps2", fetch)
        commands.append("add ps2 /")
        start += [r"call X:\ps2.cmd || exit /b 1",
                  'powershell.exe -NoProfile -NonInteractive -Command '
                  '"if ($PSVersionTable.PSVersion.Major -ne 2) { exit 1 }" || exit /b 1',
                  ">COM1 echo UEFISEVEN_PS2_OK"]
    start += [">COM1 echo UEFISEVEN_WPEINIT_%PE_RC%", "echo WinPE 3.1 - wpeinit returned %PE_RC%"]
    (work / "startnet.cmd").write_text("\n".join(start) + "\n", encoding="ascii", newline="\r\n")
    subprocess.run(["wimlib-imagex", "update", "media/sources/boot.wim", "1"], cwd=work,
                   input="\n".join(commands) + "\n", text=True, check=True)
    return root


def write_disk(root, output):
    # Windows Boot Manager needs a partition on a fixed disk. Use a 1 MiB gap
    # and a 256 MiB FAT32 partition. No loop devices or administrator rights.
    mbr = bytearray(512)
    struct.pack_into("<I", mbr, 440, 0x77696E37)
    struct.pack_into("<B3sB3sII", mbr, 446, 0x80, b"\x20\x21\x00", 0x0C,
                     b"\xfe\xff\xff", 2048, 256 * 2048)
    mbr[510:] = b"\x55\xaa"
    with output.open("xb") as f:
        f.write(mbr)
        f.truncate(257 << 20)
    partition = str(output) + "@@1M"
    subprocess.run(["mformat", "-i", partition, "-H", "2048", "-F", "::"], check=True)
    subprocess.run(["mcopy", "-s", "-i", partition, *root.iterdir(), "::/"], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("uefiseven", type=Path, help="X64 UefiSeven.efi")
    parser.add_argument("output", type=Path, help="new raw disk image")
    parser.add_argument("--cache", type=Path, default=Path.home() / ".cache/uefiseven/pe31")
    parser.add_argument("--powershell", action="store_true",
                        help="include x64 PowerShell 2.0 and the CLR for the local MOK test")
    args = parser.parse_args()
    if not args.uefiseven.is_file() or args.output.exists():
        parser.error("supply an existing X64 EFI application and a new output path")
    for tool in ("cabextract", "ms-delta", "wimlib-imagex", "mformat", "mcopy"):
        if not shutil.which(tool):
            parser.error(f"missing tool: {tool}")
    args.cache.mkdir(parents=True, exist_ok=True)
    with args.uefiseven.open("rb") as f:
        header = f.read(64)
        if len(header) < 64 or header[:2] != b"MZ":
            parser.error("invalid EFI image")
        f.seek(struct.unpack_from("<I", header, 60)[0])
        pe = f.read(94)
        if (len(pe) != 94 or pe[:6] != b"PE\0\0\x64\x86" or
                pe[24:26] != b"\x0b\x02" or pe[92:94] != b"\x0a\0"):
            parser.error("expected a PE32+ X64 EFI application")
    with tempfile.TemporaryDirectory(dir=args.output.resolve().parent) as tmp:
        work = Path(tmp)
        root = stage(args.cache, work, args.uefiseven, args.powershell)
        disk = work / "pe31.img"
        write_disk(root, disk)
        # Publish only a completed disk, without replacing an existing file.
        os.link(disk, args.output)
    print(f"Created {args.output}")


if __name__ == "__main__":
    main()
