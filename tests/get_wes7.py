#!/usr/bin/env python3
"""Extract the WinPE test inputs from Microsoft's English WES7 SP1 x64 IBW evaluation."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
from pathlib import Path
import shutil
import subprocess
import tempfile

from create_pe31 import fetch
from pe31_mok.runtime import package_path

# Microsoft Download Center 11887. The first volume is a self-extracting RAR.
BASE = ("https://download.microsoft.com/download/1/b/5/1b5fde63-da91-4a22-a320-91e002de1326/"
        "Standard_7SP1_64bit/Standard%207%20SP1%2064bit%20IBW.part")
PARTS = (
    "619284784fb1c219ca1762d06521722262efc6e9187b3b85f301a175026c5f9a",
    "82ab3bb6faabb6b7f7ee814225b4910f23a1b3b682d770de00f2b68b53ecb01a",
    "20584b8ad3a8813b06990df21e23205279b302f86d1bfba0a4c2abcf78197aa6",
    "34de9dcadef3bf331ec9822f338ba0f50b0dc37b3b9a0774c82cec0d2749e9ba",
    "3350b865f0ab7c03ab39af8f5b285a2fe62e322a5cc0b572833a59a549951103",
    "baf9961a2b0d39d2e460c17d79f5e143d5859df355b3bb2548f5f1222aae3147",
    "2837dd67b3a842634c5c0b64772e7f51a68a67d1317f0d46cdbb3015c1ce951c",
)
ISO_SHA256 = "a371d165c6f6e6012ba6f01942abb252e613fad454557fc32e48f0130e0934ec"
# Contiguous UDF extents in this ISO, in byte order. Stream them without mounting
# the DVD or writing a second multi-gigabyte copy of the installation media.
FILES = (
    (29714432, 297226262, "sources/install.wim"),
    (1998184448, 37673455, "DS/Packages/" + package_path("netfx20client")),
    (2035859456, 13397206, "DS/Packages/" + package_path("netfx20")),
    (2085627904, 682310, "DS/Packages/" + package_path("netfx35client")),
    (2156986368, 3541286, "DS/Packages/" + package_path("powershell")),
    (3183532032, 32984258, "DS/Packages/" + package_path("lang")),
)


def extract(stream, dvd):
    digest = sha256()

    def consume(count, output=None):
        while count:
            block = stream.read(min(count, 1024 * 1024))
            if not block:
                raise ValueError("Truncated WES7 ISO")
            digest.update(block)
            if output:
                output.write(block)
            count -= len(block)

    position = 0
    for offset, length, name in FILES:
        consume(offset - position)
        target = dvd / name
        target.parent.mkdir(parents=True, exist_ok=True)
        with target.open("xb") as output:
            consume(length, output)
        position = offset + length
    consume(3625994240 - position)
    if stream.read(1) or digest.hexdigest() != ISO_SHA256:
        raise ValueError("Unexpected WES7 ISO size or SHA-256")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dvd", type=Path, help="new directory for the six test inputs")
    args = parser.parse_args()
    if args.dvd.exists():
        parser.error("use a new DVD directory")
    unrar = shutil.which("unrar-nonfree") or shutil.which("unrar")
    if not unrar:
        parser.error("install unrar for multi-volume RAR support, or supply a local DVD")

    with tempfile.TemporaryDirectory(dir=args.dvd.parent) as tmp:
        work = Path(tmp)

        def download(number):
            suffix = "exe" if number == 1 else "rar"
            size = 105101057 if number == 7 else 500000000
            return fetch(work, f"wes.part{number}.rar", f"{BASE}{number}.{suffix}", size, PARTS[number - 1])

        with ThreadPoolExecutor(max_workers=4) as pool:
            volumes = list(pool.map(download, range(1, len(PARTS) + 1)))
        print("Verified all seven WES7 parts. Extracting PowerShell test media.", flush=True)
        # Treat part 1 as data. Never execute the self-extractor.
        with subprocess.Popen([unrar, "p", "-inul", "-p-", volumes[0]], stdout=subprocess.PIPE) as proc:
            try:
                extract(proc.stdout, work / "dvd")
            except BaseException:
                proc.kill()
                raise
            if proc.wait():
                raise RuntimeError("WES7 extraction failed")
        (work / "dvd").rename(args.dvd)
        print("Verified WES7 ISO and extracted the five CABs and install.wim.", flush=True)


if __name__ == "__main__":
    main()
