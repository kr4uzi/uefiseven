# Boot through shim from the internal EFI partition

Use this route on an existing UEFI x64 Windows installation. It requires neither
an external drive nor a Linux installation. Firmware must already trust the
Microsoft third-party signature on shim. A Windows-only CA is insufficient.
Secure Boot must be active for the enrollment request. Save a working recovery
path and any BitLocker recovery key first.

1. Firmware authenticates Debian shim in `\EFI\UefiSeven\shimx64.efi`.
2. Shim starts its matching MokManager (`mmx64.efi`) for an enrollment request.
   You approve the public certificate at the physical console.
3. Shim 16.1 reads `options.csv` next to `shimx64.efi`. The installer
   writes `UefiSeven.efi,` in UTF-16LE, including the trailing comma.
   Shim checks the signature and SBAT metadata of `UefiSeven.efi` before
   starting it. No GRUB files are needed.
4. From this directory UefiSeven calls `LoadImage` on the existing
   `\EFI\Microsoft\Boot\bootmgfw.efi` on the same partition. The normal
   signature and revocation checks still apply. This setup does not pin a
   particular Microsoft signer or verify the Windows kernel independently.

**Boot through shim every time.** MOK trust is shared with other shim users on
the PC. It does not change PK, KEK, db or dbx. It cannot restore trust in an
old Windows Boot Manager whose signer is absent or revoked. Check that the
original signed Windows Boot Manager is still at the path above before starting.
Restore any earlier direct UefiSeven installation first.

## Prepare the three EFI applications

Follow [the signing steps](README.md#1-on-the-signing-pc) using an X64 image
built with `build_uefiseven.sh` from this branch. It includes the required
`.sbat` section before signing. Transfer only `UefiSeven.signed.efi`,
`UefiSeven.cer` and the scripts to the target if you sign on another PC.

From the repository root, run this helper on any preparation PC with a recent
[7-Zip](https://www.7-zip.org/) installed. It downloads the pinned Debian 13
amd64 [shim](https://packages.debian.org/trixie/amd64/shim-signed/download)
and [MokManager](https://packages.debian.org/trixie/amd64/shim-helpers-amd64-signed/download)
packages from Debian. It checks the published SHA-256 before extraction,
then checks both EFI file hashes. Debian's shim 16.1 carries Microsoft
third-party UEFI signatures for [both 2011 and 2023](https://wiki.debian.org/SecureBoot/CAChanges).
Firmware must accept at least one. The separate Windows boot manager needs
its own applicable trust anchor.

```powershell
.\SecureBoot\Get-UefiSevenShim.ps1
```

Use `-SevenZipPath` for a non-default installation. If Windows 7 cannot
negotiate TLS 1.2, use the exact filenames from [shim-packages.txt](shim-packages.txt)
under `https://deb.debian.org/debian/pool/main/s/`. Place both downloaded
`.deb` files in one directory and pass `-PackageDirectory`. The helper keeps
certificate validation enabled. Microsoft's symbol server is not the source
for Debian shim, MokManager or 7-Zip.

Alternatively, skip 7-Zip by running the following command on Linux with
curl, coreutils and dpkg-deb. Neither package is installed on the host.

```bash
bash SecureBoot/get-shim.sh
```

Transfer the resulting `shim` directory next to `UefiSeven.cer`. Use a
reviewed, updated package if the pinned version is ever revoked. Do not
weaken the platform's revocation policy.

## Queue enrollment in Windows

Use **elevated 64-bit Windows PowerShell** on the target. Choose an unused
letter for the EFI System Partition (ESP). Verify the device and the displayed
certificate fingerprint against your signing PC before confirming.

```powershell
mountvol.exe S: /S
.\SecureBoot\Request-UefiSevenMok.ps1 -DriveLetter S -RegisterShim -WhatIf
.\SecureBoot\Request-UefiSevenMok.ps1 -DriveLetter S -RegisterShim
mountvol.exe S: /D
```

- The script stages `shimx64.efi`, `mmx64.efi`, `options.csv`, `UefiSeven.efi`
  and `UefiSeven.cer` in `\EFI\UefiSeven`. It refuses to overwrite different
  files and leaves the Windows boot files in place.
- Choose a unique one-time password of 12 to 64 ASCII letters and digits.
  Use characters you can type with the firmware keyboard layout. Windows
  queues `MokNew` and `MokAuth` and verifies the readback. Other pending
  requests block enrollment. The script never writes the enrolled MOK list.
- **`-RegisterShim` changes the default boot order**. It asks BCDEdit to copy
  the Windows entry, points the copy at shim and puts that copy first. Keep
  the printed identifier. The original Windows entry remains available.
  Omit this flag to use an existing shim entry or select the new path in
  firmware yourself. If BCDEdit fails after the request is queued, select
  `\EFI\UefiSeven\shimx64.efi` manually. Do not queue a second request.
- There is no automatic restart. If Windows cannot access firmware variables,
  use `-StageOnly` without `-RegisterShim` to copy files only. Boot the shim
  manually and choose **Enroll key from disk** in MokManager, then select
  `\EFI\UefiSeven\UefiSeven.cer`. Only use this fallback when there is no
  pending request.

## At the next boot

Choose **Enroll MOK**, inspect the certificate, then select **Continue** and
**Yes**. Enter the one-time password and reboot through the same shim. This
usually takes a second restart. Cancel if the certificate does not match.
Once Windows starts through shim, check for the certificate in the runtime
copy of the MOK list from an elevated prompt.

```powershell
.\SecureBoot\Request-UefiSevenMok.ps1 -CheckOnly
```

A `True` result means the certificate was visible in `MokListRT` on this boot.
Check Secure Boot state separately. Booting Windows directly can leave this
variable unavailable.

## If shim cannot find `grubx64.efi`

Shim falls back to that name if `options.csv` is missing. Check for both
`options.csv` and `UefiSeven.efi` beside `shimx64.efi`. To restore a missing
file, mount the ESP as above and run this command with the same signed
image, certificate and shim files.

```powershell
.\SecureBoot\Request-UefiSevenMok.ps1 -DriveLetter S -StageOnly
```

This leaves enrollment and boot order unchanged. The script refuses to
replace a file with different contents.

## Rollback

Select the original Windows Boot Manager or another working trusted recovery
entry first. Verify it boots. Remove only the new UefiSeven firmware entry
identified by the saved GUID, then the dedicated `\EFI\UefiSeven` files.
Removing files leaves the MOK enrolled. To retire the key, request removal
of this specific certificate via `mokutil --delete UefiSeven.cer` from a
trusted Linux environment and confirm in MokManager. Check other shim users
before retiring a shared key.

## Verification limits

CI checks Windows signing, the request format, conflict handling, simulated
BCDEdit operations and the boot path with an already enrolled disposable MOK.
The [optional WinPE 3.1 test](../tests/pe31_mok/README.md) runs the installer
with Windows PowerShell 2.0, a mounted FAT32 ESP, live BCDEdit writes and
keyboard approval in OVMF. It verifies automatic startup through shim after
enrollment and on cold start. Test the full Windows 7 installation and
recovery path separately on the intended machine.

See [shim's variable format](https://github.com/rhboot/shim/blob/main/MokVars.txt),
[the MokManager walkthrough](https://documentation.suse.com/en-us/sles/15-SP7/html/SLES-all/cha-uefi.html)
and [Windows firmware variable access](https://learn.microsoft.com/windows/win32/api/winbase/nf-winbase-setfirmwareenvironmentvariablew).
