#Requires -Version 2.0
[CmdletBinding(SupportsShouldProcess = $true)]
param(
    [Parameter(Mandatory = $true)][ValidatePattern('^[A-Za-z]$')][string]$DriveLetter,
    [string]$CertificatePath = '.\UefiSeven.cer',
    [switch]$RestartToFirmware
)

$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'Common.ps1')

$cert = Read-PublicCertificate $CertificatePath
$volume = Get-WmiObject -Class Win32_Volume -Filter "DriveLetter='$($DriveLetter):'"
if (@('FAT', 'FAT32') -notcontains $volume.FileSystem) { throw 'Choose a FAT or FAT32 volume readable by your firmware.' }
$file = "$($DriveLetter):\UefiSeven.cer"
$target = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($file)
if (!(Test-Path -LiteralPath $target) -and $PSCmdlet.ShouldProcess($file, 'Stage public certificate')) {
    $stream = [IO.File]::Open($target, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
    try { $stream.Write($cert.RawData, 0, $cert.RawData.Length) } finally { $stream.Dispose() }
}

if (!$WhatIfPreference) {
    if (!(Test-Path -LiteralPath $target)) { return }
    $staged = Read-PublicCertificate $target
    if ([Convert]::ToBase64String($staged.RawData) -cne [Convert]::ToBase64String($cert.RawData)) {
        throw "A different certificate is present at $file."
    }
    Write-Host "In firmware, append $file to the Secure Boot db. Keep existing keys."
    Write-Host "Certificate SHA256: $(Get-CertificateFingerprint $staged)"
}
if ($RestartToFirmware -and [Environment]::OSVersion.Version -lt [version]'6.2') {
    Write-Warning 'Windows 7 cannot request firmware setup. Restart and use the firmware hotkey.'
    return
}
if ($RestartToFirmware -and $PSCmdlet.ShouldProcess($env:COMPUTERNAME, 'Restart into firmware settings now')) {
    if ($PSCmdlet.ShouldContinue('Save work and have your BitLocker recovery key ready. Restart now?', 'UEFI setup')) {
        & "$env:SystemRoot\System32\shutdown.exe" /r /fw /t 0
        if ($LASTEXITCODE -ne 0) { throw 'Could not restart to firmware. Enter setup manually.' }
    }
}
