# Test the Windows PowerShell 2.0 installer in WinPE 3.1

This test runs the UefiSeven installer inside x64 WinPE 3.1 on a fresh
GPT disk in QEMU. WinPE stands in for an installed Windows 7 system.
WinPE runs from NTFS. The EFI System Partition is FAT32. The guest runs
the repository's MOK installer and the stock BCDEdit against live OVMF
variables. The test approves enrollment in MokManager, checks the next
boot through shim, then starts a new QEMU process on the same disk and
firmware to check persistence.

In **Build UefiSeven**, the optional **winpe31** input runs this scenario
after the two direct boot checks. It uses the Ubuntu signer for bootstrap
and the Windows-signed EFI for MOK enrollment. The local launcher below
runs just the installer scenario with two disposable Linux signers.

## Run from the repository root

Use an unsigned X64 build. Keep Microsoft media, generated images and
test keys outside the repository. The launcher builds an image with the
PowerShell runtime already in boot.wim. No DVD or separate payload is needed.

Install the [WinPE builder dependencies](../../README.md#optional-windows-pe-31-boot-test)
including ms-delta. On Debian or Ubuntu the additional packages are

~~~sh
sudo apt install openssl sbsigntool curl dpkg mtools cabextract wimtools \
  ovmf qemu-system-x86 python3-virt-firmware python3-hivex gcc-mingw-w64-x86-64
~~~

Use the system Python 3.11 or later with the hivex bindings. The default
firmware directory is /usr/share/OVMF. Set OVMF_DIR for a different location
containing OVMF_CODE_4M.secboot.fd and OVMF_VARS_4M.ms.fd. Set CC_WIN64
to override x86_64-w64-mingw32-gcc. The compiler needs the wimgapi import library.

~~~sh
EFI=../edk2/Build/UefiSevenPkg/RELEASE_GCC5/X64/UefiSeven.efi
lab=$(mktemp -d)/pe31-mok
bash tests/smoke_pe31_mok.sh "$EFI" "$lab"
~~~

The launcher requires a new directory. It creates two independent test
signers, downloads the pinned Debian shim pair and runs the WinPE builder
with `--powershell`. The guest has no network device. Look in `$lab/run`
for the results.

## Build just the image

~~~sh
python3 tests/create_pe31.py UefiSeven.signed.efi pe31-ps2.img --powershell
~~~

The basic builder uses about 559 MiB of Microsoft downloads for WinPE 3.1
and KB5073695. The optional PowerShell runtime adds 42 HTTP ranges
(23,005,135 bytes, 21.94 MiB) from the [Microsoft Hyper-V Server 2008 R2 SP1
ISO](https://www.microsoft.com/en-us/download/details.aspx?id=20196).
Both sources share the verified cache at `~/.cache/uefiseven/pe31` or
`--cache`. Omit `--powershell` for the basic image.

The range map is specific to this ISO. The builder requires exact HTTP 206
responses and checks the map, compressed ranges and extracted resources
against pinned SHA-256 hashes. It uses libwim from wimtools to decompress
207 WIM resources into 276 paths. Only private VC80 manifest copies have
their assembly identity adjusted. No Microsoft binaries are stored here.
The guest loads the registry settings needed by the CLR and PowerShell
`Add-Type`. This test fixture does not install the SecureBoot cmdlets.

## Rerun with the same media

Use a new output path each time. This step uses only local files.

~~~sh
/usr/bin/python3 tests/pe31_mok/run.py "$lab/pe31.img" "$lab/bootstrap/UefiSeven.cer" \
  "$lab/mok" "$lab/run2" --shim "$lab/shim"
~~~

To test a Windows signature, replace "$lab/mok" with the directory containing
UefiSeven.signed.efi and UefiSeven.cer from a disposable Windows signing
run. The bootstrap and MOK certificates must be different. The default shim
directory is ./shim.

The runner keeps the serial traces and scratch images in the output directory.
Allow several GiB for the images. Remove the lab when finished. Only run the
guest scripts inside this disposable VM. The registry template is for its
X:\Windows installation. Never import it on the host or use the test signers
on physical machines.

## What the result means

- **Setup** copies the input image, adds only the bootstrap signer to a private
  Microsoft-keyed OVMF store, and applies WinPE to a new 3 GiB disk. A size
  and random marker check protects the DiskPart target. BCDEdit /store
  creates the initial Windows store. The harness sets its Description\System
  flag and leaves firmware object discovery to Windows.
- **Registration** starts from that disk with the setup drive removed.
  The guest mounts the ESP at S: and calls Request-UefiSevenMok.ps1 with
  -RegisterShim. No WMI package, mock drive, copied BCD, pre-enrolled MOK or
  host boot-order edit is used. The test supplies the two one-time password
  answers and suppresses the confirmation dialog. It checks the actual
  pending request, first firmware entry and duplicate registration guard.
- **Approval** uses QEMU keyboard input in MokManager after matching the
  displayed fingerprint. The host checks the complete enrolled certificate,
  unchanged firmware trust databases, boot order, original Windows files
  and loader settings, staged binaries, options.csv and the UefiSeven log.
- **Restart and cold start** require the same shim entry in BootCurrent
  and first in BootOrder, no BootNext override, active Secure Boot, successful
  wpeinit and a passing -CheckOnly. No boot-menu keys are sent.

The command exits nonzero on failure. Inspect setup.serial, live.serial and
cold.serial in order. The final success line confirms the cold start. A
graphics warning alone does not determine the result. This test covers
the installer and boot chain in OVMF. It leaves interactive PowerShell input,
physical firmware and the full Windows 7 desktop outside its scope.
