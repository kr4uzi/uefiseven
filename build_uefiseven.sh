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
out=Build/UefiSevenPkg
extra=()
if [[ ${UEFI7_PE_GOP:-0} == 1 ]]; then
    if [[ $arch != X64 ]]; then
        echo "The WinPE GOP experiment requires X64" >&2
        exit 2
    fi
    out=Build/WinPeGop
    aml="$PWD/$out"
    mkdir -p "$aml"
    iasl -tc -p "$aml/u7gop" "$root/experiments/gop-console/Console.asl"
    extra=(-D UEFI7_PE_GOP=1 -D "UEFISEVENPKG_BUILD_OPTIONS=-DUEFI7_PE_GOP -I$aml")
fi
build -a "$arch" -t GCC5 -b RELEASE -p UefiSevenPkg/UefiSevenPkg.dsc "${extra[@]}"
image="$out/RELEASE_GCC5/$arch/UefiSeven.efi"
# Shim checks SBAT on its direct child. Add the read-only section after
# GenFw (which merges input sections) and before signing the resulting PE.
vma=$(LC_ALL=C objdump -p "$image" | awk '$1 == "SizeOfImage" {print "0x" $2}')
objcopy --preserve-dates --add-section ".sbat=$root/SecureBoot/sbat.csv" \
    --set-section-flags .sbat=contents,alloc,load,readonly,data \
    --change-section-vma ".sbat=$vma" "$image"
python3 - "$arch" "$image" "$root/SecureBoot/sbat.csv" <<'PY'
from pathlib import Path
from struct import unpack_from
import sys

arch, path, csv = sys.argv[1:]
data = Path(path).read_bytes()
pe, = unpack_from('<I', data, 0x3c)
signature, machine = unpack_from('<4sH', data, pe)
magic, = unpack_from('<H', data, pe + 24)
subsystem, = unpack_from('<H', data, pe + 24 + 68)
expected = {'IA32': (0x14c, 0x10b), 'X64': (0x8664, 0x20b)}
if (data[:2] != b'MZ' or signature != b'PE\0\0' or
        (machine, magic) != expected[arch] or subsystem != 10):
    raise SystemExit(f'{path} is not a {arch} EFI application')
count, = unpack_from('<H', data, pe + 6)
optional, = unpack_from('<H', data, pe + 20)
start = pe + 24 + optional
sections = [unpack_from('<8sIIII', data, start + i * 40) for i in range(count)]
if arch == 'X64':
    alignment, = unpack_from('<I', data, pe + 24 + 32)
    if alignment < 4096 or any(section[2] % 4096 for section in sections):
        raise SystemExit('X64 sections must be page-aligned for shim')
[(name, size, rva, raw, pos)] = [s for s in sections if s[0].rstrip(b'\0') == b'.sbat']
if size > raw or data[pos:pos + size] != Path(csv).read_bytes():
    raise SystemExit('Missing or incorrect SBAT metadata')
print(f'Checked {arch} EFI application at {path}')
PY
