#Requires -Version 2.0
[CmdletBinding(SupportsShouldProcess = $true, ConfirmImpact = 'High', DefaultParameterSetName = 'Request')]
param(
    [string]$CertificatePath = '.\UefiSeven.cer',
    [Parameter(ParameterSetName = 'Check', Mandatory = $true)][switch]$CheckOnly,
    [Parameter(ParameterSetName = 'Request', Mandatory = $true)]
    [ValidatePattern('^[A-Za-z]$')][string]$DriveLetter,
    [Parameter(ParameterSetName = 'Request')][string]$ShimDirectory = '.\shim',
    [Parameter(ParameterSetName = 'Request')][string]$ImagePath = '.\UefiSeven.signed.efi',
    [Parameter(ParameterSetName = 'Request')][switch]$RegisterShim,
    [Parameter(ParameterSetName = 'Request')][switch]$StageOnly
)

$ErrorActionPreference = 'Stop'
$tools = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $tools 'Common.ps1')
. (Join-Path $tools 'Mok.ps1')

$cert = Read-PublicCertificate $CertificatePath
if ($CheckOnly) {
    Initialize-FirmwareAccess
    return Test-MokCertificate $cert
}
if ($StageOnly -and $RegisterShim) { throw 'StageOnly cannot change firmware boot order.' }
$volume = Get-WmiObject -Class Win32_Volume -Filter "DriveLetter='$($DriveLetter):'"
$root = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath("$($DriveLetter):\")
$manager = [IO.Path]::Combine($root, 'EFI\Microsoft\Boot\bootmgfw.efi')
if ($volume.FileSystem -ne 'FAT32' -or ![IO.File]::Exists($manager)) {
    throw 'Select the mounted FAT32 Windows EFI System Partition.'
}
if ([IO.File]::Exists([IO.Path]::Combine($root, 'EFI\Microsoft\Boot\bootmgfw.original.efi'))) {
    throw 'Found a previous loader installation. Verify and restore the original Windows Boot Manager first.'
}
$folder = [IO.Path]::Combine($root, 'EFI\UefiSeven')
$files = Get-ShimFiles $ShimDirectory $ImagePath $cert
$enroll = !$StageOnly
if ($enroll) {
    Initialize-FirmwareAccess
    Assert-MokReady
    if (Test-MokCertificate $cert) {
        Write-Host 'The certificate is already visible in MokListRT.'
        $enroll = $false
    }
}
$action = "Stage shim, MokManager, UefiSeven.efi, options.csv and public certificate SHA256 $(Get-CertificateFingerprint $cert)"
if ($enroll) { $action += ' and queue a MOK request' }
if ($RegisterShim) { $action += ' and put a new shim entry first in firmware boot order' }
if (!$PSCmdlet.ShouldProcess($folder, $action)) { return }

if ($enroll) {
    $list = New-MokSignatureList $cert
    $password = Read-Host 'New one-time MOK password (12-64 ASCII letters and digits)' -AsSecureString
    try { $auth = [UefiSeven.Firmware]::Authenticate($list, $password) }
    finally { $password.Dispose() }
    $password = Read-Host 'Confirm the one-time password' -AsSecureString
    try { $again = [UefiSeven.Firmware]::Authenticate($list, $password) }
    finally { $password.Dispose() }
    if ([Convert]::ToBase64String($auth) -cne [Convert]::ToBase64String($again)) {
        throw 'Passwords differ. No files or firmware variables changed.'
    }
}
Copy-ShimFiles $folder $files
if ($StageOnly) {
    Write-Host 'Files staged only. Boot shimx64.efi. Use Enroll key from disk only if the key is new and no request is pending.'
    return
}
if ($enroll) {
    Submit-MokRequest $list $auth
    Write-Host 'Request pending. Boot shim, inspect the certificate, choose Enroll MOK and enter the one-time password.'
}
if ($RegisterShim) {
    Register-ShimBootEntry $DriveLetter
} else {
    Write-Host 'Select \EFI\UefiSeven\shimx64.efi on this and subsequent boots.'
}
