#!/usr/bin/env bash
# Host checks use the same EDK II headers as the firmware build.
set -euo pipefail
edk="$(cd "${1:?Pass the path to edk2}" && pwd)"
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
src=UefiSevenPkg/Platform/UefiSeven
# In a firmware build this declaration is generated from UefiSevenPkg.dec.
printf '#include <Uefi.h>\nextern EFI_GUID gBcdWindowsBootmgrGuid;\n' > "$tmp/AutoGen.h"
gcc -std=gnu11 -Wall -Werror -fshort-wchar -ffunction-sections -fdata-sections \
    -I"$edk/MdePkg/Include/X64" -I"$edk/MdePkg/Include" -I"$src" -IUefiSevenPkg/Include \
    -include "$tmp/AutoGen.h" -Wl,--gc-sections -fsanitize=address,undefined \
    -fno-sanitize-recover=all -fno-omit-frame-pointer -fno-pie -no-pie \
    tests/test_efi.c "$src/Filesystem.c" "$src/Display.c" -o "$tmp/test_efi"
"$tmp/test_efi"
