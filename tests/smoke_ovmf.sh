#!/usr/bin/env bash
# Exercise the actual X64 application on a disposable FAT volume, with no Windows binaries.
set -euo pipefail
image="${1:?Pass the X64 UefiSeven.efi path}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
disk="$tmp/boot.img"
truncate -s 64M "$disk"
mformat -i "$disk" -F ::
dir=::/EFI/BOOT
child='bootx64[.]original[.]efi'
if [[ $# -ge 5 ]]; then
    # Exercise the dedicated on-disk shim path. MOK trust is confined to shim.
    dir=::/EFI/UefiSeven
    child='bootmgfw[.]efi'
    mmd -i "$disk" ::/EFI "$dir" ::/EFI/Microsoft ::/EFI/Microsoft/Boot
    mcopy -i "$disk" "$5/shimx64.efi.signed" "$dir/shimx64.efi"
    mcopy -i "$disk" "$5/mmx64.efi.signed" "$dir/mmx64.efi"
    mcopy -i "$disk" "$image" "$dir/UefiSeven.efi"
    printf '%s' 'UefiSeven.efi,' | iconv -f ASCII -t UTF-16LE > "$tmp/options.csv"
    mcopy -i "$disk" "$tmp/options.csv" "$dir/"
else
    mmd -i "$disk" ::/EFI "$dir"
    mcopy -i "$disk" "$image" "$dir/BOOTX64.EFI"
fi
sed -e 's/^skiperrors=0/skiperrors=1/' -e 's/^logfile=0/logfile=1/' \
    "$(dirname "$0")/../UefiSeven.ini" > "$tmp/UefiSeven.ini"
mcopy -i "$disk" "$tmp/UefiSeven.ini" "$dir/"
ovmf=${OVMF_DIR:-/usr/share/OVMF}
code="$ovmf/OVMF_CODE_4M.fd"
machine="${2:-q35}"
extra=()
expected='Not Found'

run_vm() {
    local status=0
    timeout --kill-after=5 25 qemu-system-x86_64 \
        -machine "$machine,accel=tcg" "${extra[@]}" -m 512 -nodefaults -no-reboot -nic none \
        -display none -serial "file:$tmp/serial" -device VGA \
        -drive if=pflash,format=raw,readonly=on,file="$code" \
        -drive "if=pflash,format=raw,file=$tmp/vars.fd" \
        -drive "if=virtio,format=raw,file=$disk" || status=$?
    # The firmware falls back to its menu after the expected load failure.
    if [[ $status != 124 && $status != 0 ]]; then exit "$status"; fi
}

if [[ $# -ge 4 ]]; then
    # Trust only a disposable test certificate in addition to OVMF's defaults.
    # The unsigned second application must be rejected by LoadImage.
    code="$ovmf/OVMF_CODE_4M.secboot.fd"
    machine=q35,smm=on
    extra=(-global 'driver=cfi.pflash01,property=secure,value=on')
    openssl x509 -inform DER -in "$3" -out "$tmp/db.pem"
    sbverify --cert "$tmp/db.pem" "$image"
    guid=8fa591c4-dc67-4d6f-8fb3-39dddec3a259
    if [[ $# -ge 5 ]]; then
        trust=(--append-boot-filepath '\EFI\UefiSeven\shimx64.efi')
        if [[ $# == 6 ]]; then
            trust+=(--set-json "$6")
        else
            trust+=(--add-mok "$guid" "$tmp/db.pem")
        fi
        mcopy -i "$disk" "$4" ::/EFI/Microsoft/Boot/bootmgfw.efi
    else
        trust=(--add-db "$guid" "$tmp/db.pem")
        mcopy -i "$disk" "$4" "$dir/BOOTX64.ORIGINAL.EFI"
    fi
    base="$ovmf/OVMF_VARS_4M.ms.fd"
    if [[ $# == 4 ]]; then
        # Boot the exact same signed disk before adding its signer to db.
        # A timeout or an internal shell failure does not prove enforcement.
        virt-fw-vars -i "$base" -o "$tmp/vars.fd" --secure-boot
        run_vm
        if ! grep -aiE 'failed to load Boot[0-9a-f]{4} .* from PciRoot.*: (Access Denied|Security Violation)' "$tmp/serial" ||
           mdir -i "$disk" "$dir/UefiSeven.log" >/dev/null 2>&1; then
            tail -c 2000 "$tmp/serial"
            echo 'Expected firmware to reject the unenrolled signer' >&2
            exit 1
        fi
    fi
    if [[ -n "${SHIM_TEST_CA:-}" && $# == 5 ]]; then
        # Start from an empty test store. Use a disposable platform owner
        # and the 2023 third-party CA as the only Microsoft trust anchor.
        base="$ovmf/OVMF_VARS_4M.fd"
        trust+=(--enroll-generate "UefiSeven CI" --no-microsoft --add-db "$guid" "$SHIM_TEST_CA")
    fi
    virt-fw-vars -i "$base" -o "$tmp/vars.fd" \
        "${trust[@]}" --secure-boot
    expected='(Security Violation|Access Denied)'
else
    cp "$ovmf/OVMF_VARS_4M.fd" "$tmp/vars.fd"
fi
# The second shim test starts with the actual request emitted on Windows.
# Never send any keyboard input. Merely seeing a request must not grant trust.
if [[ $# == 6 ]]; then
    virt-fw-vars -i "$tmp/vars.fd" --output-json "$tmp/before.json"
fi
run_vm
if [[ $# == 6 ]]; then
    virt-fw-vars -i "$tmp/vars.fd" --output-json "$tmp/after.json"
    tail -c 1200 "$tmp/serial"
    python3 - "$tmp" <<'PY'
import json, pathlib, sys
def read(name):
    store = json.loads((pathlib.Path(sys.argv[1]) / name).read_text())
    return {v['name']: v['data'] for v in store['variables']}
before, after = read('before.json'), read('after.json')
assert before.get('MokNew') and before.get('MokAuth'), 'Missing enrollment request'
assert not after.get('MokNew'), 'MokManager did not consume the request'
assert after.get('MokList') == before.get('MokList'), 'MOK changed without approval'
PY
    if mdir -i "$disk" "$dir/UefiSeven.log" >/dev/null 2>&1; then
        echo 'UefiSeven executed without MOK approval' >&2
        exit 1
    fi
    echo 'MokManager consumed the request and kept the key unenrolled.'
    exit 0
fi
if ! mcopy -i "$disk" "$dir/UefiSeven.log" "$tmp/log"; then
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
grep -Eiq "Unable to load '.*$child'.*$expected" "$tmp/log"
