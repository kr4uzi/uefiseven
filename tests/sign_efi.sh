#!/usr/bin/env bash
# Disposable signer for OVMF tests. Never enroll this key on a real machine.
set -euo pipefail
umask 077
if [[ $# != 2 || ! -f $1 || -e $2 || -L $2 ]]; then
    echo "Usage: $0 unsigned.efi new-output-directory" >&2
    exit 2
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cp -- "$1" "$tmp/input.efi"
# sbsign would otherwise append another signature to an already signed image.
if [[ $(LC_ALL=C sbverify --list "$tmp/input.efi" 2>&1) != 'No signature table present' ]]; then
    echo 'Expected an unsigned EFI application.' >&2
    exit 1
fi

# Each test gets a fresh key. Only the public DER and signed EFI leave tmp.
openssl req -new -x509 -newkey rsa:2048 -nodes -sha256 -days 2 \
    -subj '/CN=UefiSeven disposable OVMF test/' \
    -addext 'basicConstraints=critical,CA:FALSE' -addext 'keyUsage=critical,digitalSignature' \
    -addext 'extendedKeyUsage=codeSigning' \
    -keyout "$tmp/UefiSeven.key" -out "$tmp/UefiSeven.crt"
openssl x509 -in "$tmp/UefiSeven.crt" -outform DER -out "$tmp/UefiSeven.cer"
sbsign --key "$tmp/UefiSeven.key" --cert "$tmp/UefiSeven.crt" \
    --output "$tmp/UefiSeven.signed.efi" "$tmp/input.efi"
sbverify --cert "$tmp/UefiSeven.crt" "$tmp/UefiSeven.signed.efi"
mkdir -- "$2"
cp -- "$tmp/UefiSeven.cer" "$tmp/UefiSeven.signed.efi" "$2/"
