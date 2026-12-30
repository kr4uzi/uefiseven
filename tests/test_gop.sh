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
iasl -p "$out/test_console" tests/test_console.asl
acpiexec -b 'execute MAIN' "$out/u7gop.aml" "$out/test_console.aml" 2>&1 | tee "$out/acpiexec.log"
grep -Ei '(\[Integer\] = 0+600D)[[:space:]]*$' "$out/acpiexec.log" >/dev/null
echo "Passed WinPE console method, request size and scanline checks."
python3 -B tests/test_gop_display.py
