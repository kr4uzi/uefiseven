#!/usr/bin/env bash
# Boot the PowerShell 2.0 installer in a private VM with two fresh test signers.
set -euo pipefail
umask 077
if [[ $# != 2 || ! -f $1 ]]; then
    echo "Usage: bash $0 unsigned-x64.efi new-scratch-directory" >&2
    exit 2
fi
tests=$(cd "$(dirname "$0")" && pwd)
image=$(realpath -- "$1")
mkdir -- "$2"
cd -- "$2"
bash "$tests/sign_efi.sh" "$image" bootstrap
bash "$tests/sign_efi.sh" "$image" mok
bash "$tests/../SecureBoot/get-shim.sh"
python3 "$tests/create_pe31.py" bootstrap/UefiSeven.signed.efi pe31.img --powershell
exec /usr/bin/python3 "$tests/pe31_mok/run.py" pe31.img bootstrap/UefiSeven.cer mok run
