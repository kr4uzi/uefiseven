#!/usr/bin/env bash
# Test a create_pe31.py disk under Secure Boot. Only scratch copies are writable.
set -euo pipefail
original=${1:?Pass a WinPE 3.1 disk built with the signed X64 application}
cert=${2:?Pass its signing certificate in DER format}
shim=${3:?Pass the directory prepared by SecureBoot/get-shim.sh}
ovmf=${OVMF_DIR:-/usr/share/OVMF}
guid=8fa591c4-dc67-4d6f-8fb3-39dddec3a259
tmp=$(mktemp -d)
pid=
stop_vm() {
    if [[ -n "$pid" ]]; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" || true
        pid=
    fi
}
trap 'stop_vm; rm -rf "$tmp"' EXIT

openssl x509 -inform DER -in "$cert" -out "$tmp/signer.pem"
mcopy -i "$original@@1M" ::/EFI/BOOT/BOOTX64.EFI "$tmp/app.efi"
sbverify --cert "$tmp/signer.pem" "$tmp/app.efi"
mcopy -i "$original@@1M" ::/EFI/BOOT/BOOTX64.ORIGINAL.EFI "$tmp/manager.efi"
mcopy -i "$original@@1M" ::/EFI/Microsoft/Boot/bootmgfw.efi "$tmp/bootmgfw.efi"
cmp "$tmp/manager.efi" "$tmp/bootmgfw.efi"
echo "0b04ccd7d518d8bb81429f4468781bd53edd3a0d4a269a4759f6138004c5d626  $tmp/manager.efi" | sha256sum -c -

for route in missing-pca db mok; do
    echo "Testing WinPE via $route"
    disk="$tmp/$route.img"
    serial="$tmp/$route.serial"
    log="$tmp/$route.log"
    cp --reflink=auto "$original" "$disk"
    dir=::/EFI/BOOT
    child='\EFI\BOOT\BOOTX64.original.efi'
    base="$ovmf/OVMF_VARS_4M.ms.fd"
    trust=(--add-db "$guid" "$tmp/signer.pem")
    limit=300
    if [[ $route == missing-pca ]]; then
        # Trust the signed application but omit the Microsoft Windows PCA from db.
        base="$ovmf/OVMF_VARS_4M.fd"
        trust+=(--enroll-generate "UefiSeven test" --no-microsoft)
        limit=30
    elif [[ $route == mok ]]; then
        dir=::/EFI/UefiSeven
        child='\EFI\Microsoft\Boot\bootmgfw.efi'
        trust=(--append-boot-filepath '\EFI\UefiSeven\shimx64.efi' --add-mok "$guid" "$tmp/signer.pem")
        mmd -i "$disk@@1M" "$dir"
        mcopy -i "$disk@@1M" "$shim/shimx64.efi.signed" "$dir/shimx64.efi"
        mcopy -i "$disk@@1M" "$shim/mmx64.efi.signed" "$dir/mmx64.efi"
        mmove -i "$disk@@1M" ::/EFI/BOOT/BOOTX64.EFI "$dir/UefiSeven.efi"
        printf '%s' 'UefiSeven.efi,' | iconv -f ASCII -t UTF-16LE > "$tmp/options.csv"
        mcopy -i "$disk@@1M" "$tmp/options.csv" "$dir/"
        mmove -i "$disk@@1M" ::/EFI/BOOT/UefiSeven.ini "$dir/"
    fi
    virt-fw-vars -i "$base" -o "$tmp/$route.fd" "${trust[@]}" --secure-boot
    # Never accept evidence from a previous boot of the supplied disk.
    if mdir -i "$disk@@1M" "$dir/UefiSeven.log" >/dev/null 2>&1; then
        echo "Expected a fresh WinPE disk" >&2
        exit 1
    fi
    # Keep both UARTs present as on the reference WinPE VM. Check COM1 only.
    qemu-system-x86_64 -machine q35,accel=tcg,smm=on -cpu Nehalem -smp 2 -m 1536 \
        -global driver=cfi.pflash01,property=secure,value=on -no-reboot -nic none \
        -display none -serial "file:$serial" -serial "file:$tmp/$route.com2" -vga std \
        -drive "if=pflash,format=raw,readonly=on,file=$ovmf/OVMF_CODE_4M.secboot.fd" \
        -drive "if=pflash,format=raw,file=$tmp/$route.fd" \
        -drive "if=ide,format=raw,file=$disk" &
    pid=$!
    for ((i=0; i<limit; i++)); do
        kill -0 "$pid" 2>/dev/null || break
        if [[ -f $serial ]] && grep -aEq 'UEFISEVEN_WPEINIT_-?[0-9]+[[:space:]]' "$serial"; then
            break
        fi
        sleep 1
    done
    stop_vm
    tail -c 1500 "$serial"
    mcopy -i "$disk@@1M" "$dir/UefiSeven.log" "$log"
    tail -n 5 "$log"
    if [[ $route == missing-pca ]]; then
        grep -Fi "Unable to load '$child'" "$log" | grep -Ei 'Security Violation|Access Denied' >/dev/null
        if grep -aq 'UEFISEVEN_WPEINIT_' "$serial"; then exit 1; fi
    else
        grep -Fiq "Launch: Loaded '$child'" "$log"
        grep -Fq 'Launch: Found the Windows boot manager GUID' "$log"
        grep -aEq 'UEFISEVEN_WPEINIT_0[[:space:]]*$' "$serial"
    fi
    rm "$disk"
    echo "Passed $route"
done
