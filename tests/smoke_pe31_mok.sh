#!/usr/bin/env bash
# Boot the PowerShell 2.0 installer in a private VM with two fresh test signers.
set -euo pipefail
umask 077
if [[ ($# != 2 && $# != 3) || ! -f $1 ]]; then
    echo "Usage: bash $0 unsigned-x64.efi [mounted-wes7-sp1-ibw-dvd] new-scratch-directory" >&2
    exit 2
fi
tests=$(cd "$(dirname "$0")" && pwd)
image=$(realpath -- "$1")
if [[ $# == 3 ]]; then
    dvd=$(realpath -- "$2")
    if [[ ! -f "$dvd/sources/install.wim" || ! -d "$dvd/DS/Packages" ]]; then
        echo "Expected an English x64 WES7 SP1 IBW DVD at $dvd" >&2
        exit 2
    fi
fi
scratch=${!#}
mkdir -- "$scratch"
cd -- "$scratch"
if [[ $# == 2 ]]; then
    dvd="$PWD/wes7"
    python3 "$tests/get_wes7.py" "$dvd"
fi
bash "$tests/sign_efi.sh" "$image" bootstrap
bash "$tests/sign_efi.sh" "$image" mok
bash "$tests/../SecureBoot/get-shim.sh"
python3 "$tests/create_pe31.py" bootstrap/UefiSeven.signed.efi pe31.img
exec /usr/bin/python3 "$tests/pe31_mok/run.py" pe31.img bootstrap/UefiSeven.cer mok "$dvd" run
