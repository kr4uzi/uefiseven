#Requires -Version 2.0
[CmdletBinding(SupportsShouldProcess = $true, ConfirmImpact = 'High', DefaultParameterSetName = 'Install')]
param(
    [string]$CertificatePath = '.\UefiSeven.cer',
    [Parameter(ParameterSetName = 'Check', Mandatory = $true)][switch]$CheckOnly,
    [Parameter(ParameterSetName = 'Install')][ValidatePattern('^[0-9a-fA-F]{40}$')]
    [string]$KekThumbprint
)

$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'Common.ps1')

$cert = Read-PublicCertificate $CertificatePath
$entry = Get-CertificateEntry $cert
if ($PSCmdlet.ParameterSetName -eq 'Check' -and !(Get-Command Get-SecureBootUEFI -ErrorAction SilentlyContinue)) {
    Initialize-FirmwareAccess
    $bytes = [UefiSeven.Firmware]::Read('db')
    if (!$bytes) { return $false }
    return (@(Read-Signatures $bytes) -ccontains $entry)
}
if (!(Get-Command Get-SecureBootUEFI -ErrorAction SilentlyContinue)) {
    throw 'Direct db updates need the Windows SecureBoot module. Use firmware setup or shim on Windows 7.'
}
$mode = (Get-SecureBootUEFI -Name SetupMode).Bytes
if ($mode.Length -ne 1 -or @(0, 1) -notcontains $mode[0]) { throw 'Invalid UEFI SetupMode.' }
try {
    $db = (Get-SecureBootUEFI -Name db).Bytes
} catch {
    # A new, unprovisioned VM can have no db variable yet.
    if ($mode[0] -ne 1 -or $_.Exception.Message -notmatch 'Variable is currently undefined') { throw }
    $db = @()
}
$before = @(Read-Signatures $db)
$present = $before -ccontains $entry
if ($PSCmdlet.ParameterSetName -eq 'Check') { return $present }
if ($present) {
    Write-Host 'This certificate is already in db.'
    return
}
if ($mode[0] -eq 0 -and !$KekThumbprint) {
    throw 'User Mode requires an enrolled KEK signing key. Use the firmware menu to append the .cer to db instead.'
}
if ($KekThumbprint) {
    if ($cert.Thumbprint -eq $KekThumbprint) { throw 'Use a separate KEK for database updates.' }
    $key = Get-Item -LiteralPath "Cert:\CurrentUser\My\$KekThumbprint"
    $kek = @(Read-Signatures (Get-SecureBootUEFI -Name KEK).Bytes)
    if (!$key.HasPrivateKey -or $kek -cnotcontains (Get-CertificateEntry $key)) {
        throw 'Expected an existing KEK certificate in firmware and its private key in CurrentUser\My.'
    }
}

$fingerprint = Get-CertificateFingerprint $cert
if (!$PSCmdlet.ShouldProcess('UEFI db', "Append $($cert.Subject) (SHA256 $fingerprint)")) { return }

$temp = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString())
$null = New-Item -ItemType Directory -Path $temp
try {
    # Format the same public certificate the operator just approved.
    $cer = Join-Path $temp 'db.cer'
    $request = Join-Path $temp 'db.bin'
    [IO.File]::WriteAllBytes($cer, $cert.RawData)
    $update = Format-SecureBootUEFI -Name db -AppendWrite -FormatWithCert `
        -CertificateFilePath $cer -SignatureOwner '8fa591c4-dc67-4d6f-8fb3-39dddec3a259' `
        -Time ([DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ', [Globalization.CultureInfo]::InvariantCulture)) -SignableFilePath $request
    $newEntries = @(Read-Signatures $update.Content)
    if (!$update.AppendWrite -or $update.Name -ne 'db' -or
        $newEntries.Count -ne 1 -or $newEntries[0] -cne $entry) {
        throw 'Unexpected Secure Boot update. Nothing was written.'
    }
    $options = @{}
    if ($KekThumbprint) {
        Invoke-SignTool /sha1 $KekThumbprint /p7 $temp /p7co 1.2.840.113549.1.7.1 /p7ce DetachedSignedData $request
        $options.SignedFilePath = "$request.p7"
    }
    Set-SecureBootUEFI -Name db -AppendWrite -Time $update.Time -Content $update.Content @options | Out-Null
} finally {
    Remove-Item -LiteralPath $temp -Recurse -Force
}

$after = @(Read-Signatures (Get-SecureBootUEFI -Name db).Bytes)
if ($after -cnotcontains $entry) { throw 'Firmware did not retain the certificate. Check db before rebooting.' }
foreach ($previous in $before) {
    if ($after -cnotcontains $previous) {
        throw 'An existing entry is missing from db. Review firmware trust and recovery options before rebooting.'
    }
}
Write-Host 'Verified the certificate and the previous entries in db.'
