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
run_test() {
    local test_name="$1" module="$2"
    shift 2
    gcc -std=gnu11 -Wall -Werror -fshort-wchar -ffunction-sections -fdata-sections \
        -I"$edk/MdePkg/Include/X64" -I"$edk/MdePkg/Include" -I"$src" \
        -I"$edk/OvmfPkg/Include" -I"$edk/UefiCpuPkg/Include" -I"$edk/SignedCapsulePkg/Include" \
        -IIntelFrameworkPkg/Include -IUefiSevenPkg/Include \
        -include "$tmp/AutoGen.h" -Wl,--gc-sections -fsanitize=address,undefined \
        -fno-sanitize-recover=all -fno-omit-frame-pointer -fno-pie -no-pie \
        "tests/$test_name.c" "$src/$module.c" "$@" "$src/Display.c" -o "$tmp/$test_name"
    "$tmp/$test_name"
}
run_test test_efi Filesystem
run_test test_vbe UefiSeven
run_test test_handoff Filesystem -Wl,--wrap=Launch
