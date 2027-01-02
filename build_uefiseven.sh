#!/usr/bin/env bash
# Run against a clean EDK II tree. Use its matching BaseTools configuration.
set -e
root="$(cd "$(dirname "$0")" && pwd)"
if [[ $# != 2 || ( "$2" != X64 && "$2" != IA32 ) || ! -f "$1/edksetup.sh" ]]; then
    echo "Usage: $0 /path/to/edk2 X64|IA32" >&2
    exit 2
fi
arch="$2"
cd "$1"
export PACKAGES_PATH="$root"
export PYTHON_COMMAND=python3
# edksetup interprets its caller's positional parameters as setup options.
set --
source ./edksetup.sh
# UefiSeven only needs the EFI image tools. Avoid building unrelated Brotli and firmware-volume utilities.
make -C BaseTools/Source/C -j2 HOST_ARCH=X64 GenFw GenFfs GenSec
build -a "$arch" -t GCC5 -b RELEASE -p UefiSevenPkg/UefiSevenPkg.dsc
image="Build/UefiSevenPkg/RELEASE_GCC5/$arch/UefiSeven.efi"
python3 - "$arch" "$image" <<'PY'
from pathlib import Path
from struct import unpack_from
import sys

arch, path = sys.argv[1:]
data = Path(path).read_bytes()
pe, = unpack_from('<I', data, 0x3c)
signature, machine = unpack_from('<4sH', data, pe)
magic, = unpack_from('<H', data, pe + 24)
subsystem, = unpack_from('<H', data, pe + 24 + 68)
expected = {'IA32': (0x14c, 0x10b), 'X64': (0x8664, 0x20b)}
if (data[:2] != b'MZ' or signature != b'PE\0\0' or
        (machine, magic) != expected[arch] or subsystem != 10):
    raise SystemExit(f'{path} is not a {arch} EFI application')
print(f'Checked {arch} EFI application at {path}')
PY
