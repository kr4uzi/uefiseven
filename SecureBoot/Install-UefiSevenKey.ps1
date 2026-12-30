#Requires -Version 5.1
[CmdletBinding(SupportsShouldProcess, ConfirmImpact = 'High', DefaultParameterSetName = 'Install')]
param(
    [string]$CertificatePath = '.\UefiSeven.cer',
    [Parameter(ParameterSetName = 'Check', Mandatory)][switch]$CheckOnly,
    [Parameter(ParameterSetName = 'Install')][ValidatePattern('^[0-9a-fA-F]{40}$')]
    [string]$KekThumbprint
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Common.ps1"

# EFI_SIGNATURE_LIST can hold multiple signatures, each with its own owner GUID.
# Compare the type and the complete payload, independent of the enrolling owner.
function Read-Signatures([byte[]]$Bytes) {
    $offset = 0
    while ($offset -lt $Bytes.Length) {
        if ($Bytes.Length - $offset -lt 28) { throw 'Truncated EFI signature list.' }
        $type = [guid]::new([byte[]]$Bytes[$offset..($offset + 15)])
        $size = [BitConverter]::ToUInt32($Bytes, $offset + 16)
        $header = [BitConverter]::ToUInt32($Bytes, $offset + 20)
        $step = [BitConverter]::ToUInt32($Bytes, $offset + 24)
        $entries = [long]$size - 28 - $header
        if ($size -gt $Bytes.Length - $offset -or $step -le 16 -or
            $entries -lt $step -or $entries % $step -ne 0) {
            throw 'Invalid EFI signature list.'
        }
        $end = $offset + $size
        for ($i = $offset + 28 + $header; $i -lt $end; $i += $step) {
            "$type/$([Convert]::ToBase64String($Bytes, ($i + 16), ($step - 16)))"
        }
        $offset = $end
    }
}

function Get-CertificateEntry($Certificate) {
    # EFI_CERT_X509_GUID
    "a5c059a1-94e4-4aa7-87b5-ab155c2bf072/$([Convert]::ToBase64String($Certificate.RawData))"
}

$cert = Read-PublicCertificate $CertificatePath
$entry = Get-CertificateEntry $cert
$mode = (Get-SecureBootUEFI -Name SetupMode).Bytes
if ($mode.Length -ne 1 -or $mode[0] -notin 0, 1) { throw 'Invalid UEFI SetupMode.' }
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

$fingerprint = [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($cert.RawData)).Replace('-', '')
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
