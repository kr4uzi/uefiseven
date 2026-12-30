# Test the Windows PowerShell 2.0 installer in WinPE 3.1

This optional Linux test installs x64 WinPE 3.1 on a fresh GPT disk in QEMU.
Windows runs from NTFS. The EFI System Partition is FAT32. The guest runs
the repository's MOK installer and the stock BCDEdit against live OVMF
variables. The test approves enrollment in MokManager, checks the next
boot through shim, then starts a new QEMU process on the same disk and
firmware to check persistence.

## Run from the repository root

Use an unsigned X64 build. Keep Microsoft media, generated images and
test keys outside the repository. By default the launcher downloads the
[English x64 Windows Embedded Standard 7 SP1 Image Builder Wizard evaluation](https://www.microsoft.com/en-us/download/details.aspx?id=11887)
from Microsoft for the guest PowerShell runtime.

Install the [WinPE builder dependencies](../../README.md#optional-windows-pe-31-boot-test)
including ms-delta. On Debian or Ubuntu the additional packages are

~~~sh
sudo apt install unrar openssl sbsigntool curl dpkg mtools cabextract wimtools \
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
DVD="$lab/wes7"
~~~

The downloader checks all seven archive parts (3.1 GB total) against pinned
SHA-256 digests before calling unrar. It streams and verifies the ISO without
running the self-extractor or mounting the DVD. It keeps only five CABs and
sources/install.wim under "$lab/wes7" and removes the temporary archives.
Use the multi-volume unrar from Debian non-free or Ubuntu multiverse.

To skip that download and the unrar dependency, pass a mounted or extracted
English x64 WES7 SP1 IBW DVD directory, or a previous run's wes7 directory.
It must contain DS/Packages and sources/install.wim.

~~~sh
DVD=/mnt/wes7-sp1-x64
bash tests/smoke_pe31_mok.sh "$EFI" "$DVD" "$lab"
~~~

The launcher requires a new directory. It uses the existing signing helper
twice to create independent bootstrap and MOK signers. It downloads the
pinned Debian shim pair and calls the WinPE builder, which caches about
559 MiB from Microsoft on the first run. The VM has no network device.
Look in "$lab/run" for the results.

## Rerun with the same media

Use a new output path each time. This step uses only local files.

~~~sh
/usr/bin/python3 tests/pe31_mok/run.py "$lab/pe31.img" "$lab/bootstrap/UefiSeven.cer" \
  "$lab/mok" "$DVD" "$lab/run2" --shim "$lab/shim"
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

The runtime is a test fixture assembled from five hash-checked WES packages
and shfolder.dll from the DVD. The builder checks the complete file set and
derives CLR registration from the package manifests. PowerShell 2.0 runs
with the x64 CLR and private VC80 assemblies. No Microsoft binaries are
stored in this repository. Hosted CI remains independent of the DVD.
