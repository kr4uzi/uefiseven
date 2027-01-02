#!/usr/bin/env bash
# Build the test-only ExitBootServices probe as a freestanding X64 EFI
# application. Only EDK II's MdePkg headers are used. No library is linked.
set -euo pipefail
if [[ $# != 2 || ! -f "$1/MdePkg/Include/Uefi.h" ]]; then
    echo "Usage: $0 /path/to/edk2 output.efi" >&2
    exit 2
fi
edk="$(cd "$1" && pwd)"
here="$(cd "$(dirname "$0")" && pwd)"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# General registers only: the wrapper runs on the Windows loader's call path.
"${CLANG:-clang}" -target x86_64-unknown-windows -std=c11 -Os -Wall -Werror -Wno-microsoft-static-assert \
    -ffreestanding -fno-builtin -fno-stack-protector -fshort-wchar -mno-red-zone \
    -mgeneral-regs-only -I"$edk/MdePkg/Include" -I"$edk/MdePkg/Include/X64" \
    -c "$here/EbsRetryProbe.c" -o "$tmp/probe.obj"
"${LLD_LINK:-lld-link}" -subsystem:efi_application -entry:ProbeMain -nodefaultlib \
    -out:"$2" "$tmp/probe.obj"
echo "Built $2"
