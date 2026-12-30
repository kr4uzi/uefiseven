# Sign UefiSeven for PCs you manage

Key creation, EFI signing and certificate staging target **Windows 7 SP1 x64
with its built-in Windows PowerShell 2.0** or newer Windows PowerShell. Use a
fully patched system with SHA-2 support. Run the examples from the repository
root. Back up the original EFI files, prepare recovery media and save any
BitLocker recovery key before changing firmware trust.

CI exercises the same scripts on Windows Server 2025 with Windows PowerShell
5.1. Windows 7 and its older PowerShell runtime still need a hardware or VM test.

## 1. On the signing PC

Windows supplies CertEnroll and the Authenticode signing cmdlet. This path
needs no SDK, module downloads or symbol server access. Start with an unsigned
UefiSeven build you trust. Anyone who can use your signing key
can authorize EFI applications on every machine that trusts that key.

```powershell
.\SecureBoot\New-UefiSevenKey.ps1
.\SecureBoot\Sign-UefiSeven.ps1 -ImagePath .\UefiSeven.efi
```

Run the first command **once**. It creates a non-exportable 2048-bit RSA key in
`Cert:\CurrentUser\My` and exports only the public certificate to `UefiSeven.cer`.
Save its SHA-256 fingerprint separately. Keep the signing profile secure.
Losing it means creating a new key and enrolling a new certificate on each PC.

Sign later builds under the same account. Use `-CertificatePath` to select a
different public certificate and `-OutputPath` for a new output file. The scripts
refuse to overwrite files or re-sign an already signed image. The Windows root
store is unchanged.

## 2. On each target PC

Transfer the public certificate and the scripts. Check the fingerprint against
the signing PC before approving any request. This works on Windows 7.

```powershell
certutil.exe -hashfile .\UefiSeven.cer SHA256
```

Choose **one** enrollment method.

### Microsoft-signed shim and MOK (no USB)

Follow [the internal ESP and next-boot enrollment guide](MOK.md). Windows stages
the signed files and queues an enrollment request. You approve the certificate
in MokManager. This route keeps the original Windows files in place and uses
shim on every boot. Skip the direct db instructions below.

### Firmware menu (typical OEM machine)

Use a FAT32 filesystem the firmware can read. Replace `E` with its drive letter.
This stages only the public certificate at the drive root. It leaves the drive
layout intact. An internal EFI System Partition (ESP) also works if the firmware
file picker exposes it. Mount it from an elevated prompt with
`mountvol.exe E: /S` using an unused letter. Unmount with `mountvol.exe E: /D`
after staging. A FAT32 USB drive remains an option.

```powershell
.\SecureBoot\Prepare-UefiSevenEnrollment.ps1 -DriveLetter E
```

On Windows 7 restart manually and use the firmware hotkey. On a supported
newer Windows target the following variant also prompts for an immediate
restart into UEFI settings. Run it as administrator after saving work.

```powershell
.\SecureBoot\Prepare-UefiSevenEnrollment.ps1 -DriveLetter E -RestartToFirmware
```

1. If the PC lacks restart-to-firmware support, enter setup with its normal hotkey.
2. Open Secure Boot key management. Look for **db / Authorized Signatures**
   and **Append from file**, then choose `UefiSeven.cer` (X.509 DER).
   Keep existing entries, PK, KEK and dbx. Cancel if the only choices are
   clearing keys or replacing the database.
3. Save, boot back into Windows and check enrollment below. Verify Secure Boot
   is still enabled.

Windows can request the firmware UI. The firmware controls the menu and approval.
Some PCs lack a custom append option. A shim MOK enrollment prompt manages a
separate database and does not authorize direct firmware boot of UefiSeven.

### Authorized PowerShell append (managed machines and lab VMs)

This optional direct update requires **elevated Windows PowerShell 5.1** and
the Windows SecureBoot module on Windows 10 or 11. Windows 7 lacks these
firmware cmdlets. In normal User Mode this needs a separate
KEK already enrolled in firmware and accessible for signing through
`Cert:\CurrentUser\My` with the Windows SDK **Signing Tools for Desktop Apps**
for the detached update signature. An OEM PC usually has no such
private key available to you. Keep private KEKs on their managed signing devices.

```powershell
$kek = 'REPLACE_WITH_EXISTING_KEK_THUMBPRINT'
.\SecureBoot\Install-UefiSevenKey.ps1 -KekThumbprint $kek -WhatIf
.\SecureBoot\Install-UefiSevenKey.ps1 -KekThumbprint $kek
```

Only when the machine is already in **Setup Mode** can you omit
`-KekThumbprint`. Setup Mode is distinct from switching Secure Boot off.
The script never enters Setup Mode, clears keys or enables Secure Boot.
Complete normal platform provisioning separately on a new VM.

The script prompts before appending, skips duplicates and reads back the
database to check for the new certificate and all old entries. If firmware
reports an error or drops entries, review recovery options before restarting.

## 3. Verify and install

From an elevated prompt, check for the certificate in db. Windows 7 uses
the native firmware read API. A result of `True` checks membership only.
Verify Secure Boot is enabled separately in setup, or with
`Confirm-SecureBootUEFI` on a system with the SecureBoot module.

```powershell
.\SecureBoot\Install-UefiSevenKey.ps1 -CheckOnly
```

Use `UefiSeven.signed.efi` for the two UefiSeven copies in the
[installation instructions](../README.md#installing-windows-7-x64).
Leave each Windows `*.original.efi` unmodified. Firmware checks the next
application separately. A missing trust anchor or a dbx revocation can still
block Windows Boot Manager. To retire this key, first restore a working trusted
boot path, then remove only this certificate from db through firmware setup.

See Microsoft's [Secure Boot variable commands](https://learn.microsoft.com/powershell/module/secureboot/set-securebootuefi)
and [restart options](https://learn.microsoft.com/windows-server/administration/windows-commands/shutdown).
