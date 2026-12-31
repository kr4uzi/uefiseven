#!/usr/bin/env bash
# Build the separate X64 experiment and verify its AML and QEMU display configuration.
set -euo pipefail
edk=$(cd "$1" && pwd)
cd "$(dirname "$0")/.."
out="$edk/Build/WinPeGop"
UEFI7_PE_GOP=1 bash build_uefiseven.sh "$edk" X64
x86_64-w64-mingw32-gcc-posix -Wall -Wextra -Werror -O2 -s -mwindows \
    -o "$out/U7Console.exe" experiments/gop-console/Console.c -ladvapi32 -luser32 -lgdi32
# A console-subsystem image would allocate a visible console on GUI launches.
LC_ALL=C x86_64-w64-mingw32-objdump -p "$out/U7Console.exe" | grep -E '^Subsystem[[:space:]]+0*2[[:space:]]'
gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
    -fno-sanitize-recover=all -fno-pie -no-pie \
    tests/test_gop_pixels.c -o "$out/test_gop_pixels"
"$out/test_gop_pixels"
src=UefiSevenPkg/Platform/UefiSeven
gcc -std=gnu11 -Wall -Werror -fshort-wchar -ffunction-sections -fdata-sections \
    -I"$edk/MdePkg/Include/X64" -I"$edk/MdePkg/Include" -I"$src" -I"$out" \
    -I"$edk/OvmfPkg/Include" -I"$edk/UefiCpuPkg/Include" -I"$edk/SignedCapsulePkg/Include" \
    -IIntelFrameworkPkg/Include -IUefiSevenPkg/Include \
    -DUEFI7_PE_GOP -Wl,--gc-sections -fsanitize=address,undefined \
    -fno-sanitize-recover=all -fno-omit-frame-pointer -fno-pie -no-pie \
    tests/test_gop_framebuffer.c "$src/WinPeGop.c" "$src/Display.c" -o "$out/test_gop_framebuffer"
"$out/test_gop_framebuffer" "$out/u7gop-low.aml" "$out/u7gop-high.aml"
iasl -p "$out/test_console" tests/test_console.asl
for mapping in "low:0x80000000 800 600 832 1" "high:0x102000000 1920 1080 1920 0"; do
    name=${mapping%%:*}
    addr=${mapping#*:}
    acpiexec -b "execute MAIN $addr" "$out/u7gop-$name.aml" "$out/test_console.aml" 2>&1 | tee "$out/acpiexec-$name.log"
    grep -Ei '(\[Integer\] = 0+600D)[[:space:]]*$' "$out/acpiexec-$name.log" >/dev/null
done
# DSDT revision 1 still supports the low address; no high-address SSDT is
# installed under revision 1 (covered by the EFI host rejection check).
printf 'DefinitionBlock ("", "DSDT", 1, "UEFI7", "U7LEGACY", 1) {}\n' > "$out/dsdt32.asl"
iasl -p "$out/dsdt32" "$out/dsdt32.asl"
acpiexec -b "execute MAIN 0x80000000 800 600 832 1" "$out/dsdt32.aml" "$out/u7gop-low.aml" "$out/test_console.aml" 2>&1 | tee "$out/acpiexec-low-32.log"
grep -Ei '(\[Integer\] = 0+600D)[[:space:]]*$' "$out/acpiexec-low-32.log" >/dev/null
echo "Passed WinPE geometry, bounded block and partial-block checks."
python3 -B tests/test_gop_display.py
