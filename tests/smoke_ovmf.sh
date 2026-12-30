#!/usr/bin/env bash
# Exercise the actual X64 application on a disposable FAT volume, with no Windows binaries.
set -euo pipefail
image="${1:?Pass the X64 UefiSeven.efi path}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
disk="$tmp/boot.img"
truncate -s 64M "$disk"
mformat -i "$disk" -F ::
mmd -i "$disk" ::/EFI ::/EFI/BOOT
mcopy -i "$disk" "$image" ::/EFI/BOOT/BOOTX64.EFI
sed -e 's/^skiperrors=0/skiperrors=1/' -e 's/^logfile=0/logfile=1/' \
    "$(dirname "$0")/../UefiSeven.ini" > "$tmp/UefiSeven.ini"
mcopy -i "$disk" "$tmp/UefiSeven.ini" ::/EFI/BOOT/
code=/usr/share/OVMF/OVMF_CODE_4M.fd
machine="${2:-q35}"
extra=()
expected='Not Found'
if [[ $# == 4 ]]; then
    # Trust only a disposable test certificate in addition to OVMF's defaults.
    # The unsigned second application must be rejected by LoadImage.
    code=/usr/share/OVMF/OVMF_CODE_4M.secboot.fd
    machine=q35,smm=on
    extra=(-global driver=cfi.pflash01,property=secure,value=on)
    openssl x509 -inform DER -in "$3" -out "$tmp/db.pem"
    sbverify --cert "$tmp/db.pem" "$image"
    virt-fw-vars -i /usr/share/OVMF/OVMF_VARS_4M.ms.fd -o "$tmp/vars.fd" \
        --add-db 8fa591c4-dc67-4d6f-8fb3-39dddec3a259 "$tmp/db.pem" --secure-boot
    mcopy -i "$disk" "$4" ::/EFI/BOOT/BOOTX64.ORIGINAL.EFI
    expected='(Security Violation|Access Denied)'
else
    cp /usr/share/OVMF/OVMF_VARS_4M.fd "$tmp/vars.fd"
fi
status=0
timeout --kill-after=5 25 qemu-system-x86_64 \
    -machine "$machine,accel=tcg" "${extra[@]}" -m 512 -nodefaults -no-reboot -nic none \
    -display none -serial "file:$tmp/serial" -device VGA \
    -drive if=pflash,format=raw,readonly=on,file="$code" \
    -drive "if=pflash,format=raw,file=$tmp/vars.fd" \
    -drive "if=virtio,format=raw,file=$disk" || status=$?
# The firmware falls back to its menu after the expected load failure.
if [[ $status != 124 && $status != 0 ]]; then exit "$status"; fi
if ! mcopy -i "$disk" ::/EFI/BOOT/UefiSeven.log "$tmp/log"; then
    tail -c 2000 "$tmp/serial"
    exit 1
fi
cat "$tmp/log"
# OVMF's QemuVideoDxe provides an INT 10h handler for the emulated VGA.
# Require positive detection and ensure no replacement was attempted.
grep -Fq 'Preserving existing Int10h handler' "$tmp/log"
if grep -Eq 'CanWriteAtAddress:|Int10h IVT entry modified|EnsureMemoryLock:' "$tmp/log"; then
    echo 'Attempted to replace a firmware-owned handler' >&2
    exit 1
fi
grep -Eiq "Unable to load '.*bootx64[.]original[.]efi'.*$expected" "$tmp/log"
