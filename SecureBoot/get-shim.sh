#!/usr/bin/env bash
# Offline preparation for Windows PCs. No package is installed on this host.
set -euo pipefail
root=$(cd "$(dirname "$0")" && pwd)
dest=$PWD/shim
mkdir "$dest"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
while read -r hash path; do
    mkdir -p "$(dirname "$path")"
    curl --retry 3 -fsSL -o "$path" "https://deb.debian.org/debian/pool/main/s/$path"
done < "$root/shim-packages.txt"
sha256sum -c "$root/shim-packages.txt"
for deb in */*.deb; do dpkg-deb -x "$deb" unpacked; done
cp unpacked/usr/lib/shim/{shimx64.efi.signed,mmx64.efi.signed} "$dest/"
sha256sum "$dest"/*.efi.signed
