#!/usr/bin/env bash
# Host checks use the same EDK II headers as the firmware build.
set -euo pipefail
edk="$(cd "${1:?Pass the path to edk2}" && pwd)"
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
tests=tests/100_unit
src=UefiSevenPkg/Platform/UefiSeven
# The modules call EDK II functions that a test does not reach. The linker must
# drop unused code. Apple's checks for missing functions before it does that.
link=(-Wl,--gc-sections -fno-pie -no-pie)
if [[ $(uname) == Darwin ]]; then
    link=(-Wl,-dead_strip -Wl,-undefined,dynamic_lookup)
fi
# In a firmware build this declaration is generated from UefiSevenPkg.dec.
printf '#include <Uefi.h>\nextern EFI_GUID gBcdWindowsBootmgrGuid;\n' > "$tmp/AutoGen.h"
# A test and the modules that it is linked with.
run_test() {
    local test_name="$1"
    shift
    gcc -std=gnu11 -Wall -Werror -fshort-wchar -ffunction-sections -fdata-sections \
        -I"$edk/MdePkg/Include/X64" -I"$edk/MdePkg/Include" -I"$edk/MdePkg" -I"$src" \
        -I"$edk/OvmfPkg/Include" -IIntelFrameworkPkg/Include -IUefiSevenPkg/Include \
        -include "$tmp/AutoGen.h" -DEFIAPI= -DNO_MSABI_VA_FUNCS -fsanitize=address,undefined \
        -fno-sanitize-recover=all -fno-omit-frame-pointer "${link[@]}" \
        "$tests/$test_name.c" "$tests/print_lib.c" "${@/#/$src/}" -o "$tmp/$test_name"
    "$tmp/$test_name"
}
run_test test_settings
run_test test_boot_configuration BootConfiguration.c Hive.c Filesystem.c
run_test test_efi Filesystem.c Display.c
run_test test_vbe UefiSeven.c Display.c
run_test test_handoff Filesystem.c Display.c Settings.c
