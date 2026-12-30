#Requires -Version 2.0
[CmdletBinding()]
param(
    [string]$OutputDirectory = '.\shim',
    [string]$PackageDirectory,
    [string]$SevenZipPath = "$env:ProgramFiles\7-Zip\7z.exe"
)

$ErrorActionPreference = 'Stop'
$tools = Split-Path -Parent $MyInvocation.MyCommand.Path
. (Join-Path $tools 'Common.ps1')
. (Join-Path $tools 'Mok.ps1')
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
if (!(Test-Path -LiteralPath $SevenZipPath)) {
    throw 'Provide -SevenZipPath to a recent 7z.exe, or prepare the shim folder with get-shim.sh on Linux.'
}
$zip = (Get-Item -LiteralPath $SevenZipPath).FullName

function Expand-ArchiveMember([string]$Archive, [string]$Member) {
    # Extract exactly one layer. Some 7-Zip releases otherwise open
    # the nested tar automatically and hide the data.tar.xz member.
    & $zip e '-t*' -r -y "-o$temp" $Archive $Member | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "7-Zip failed extracting $Member." }
}

function Get-VerifiedPackage([string]$Path, [string]$Expected) {
    $package = Join-Path $temp 'package.deb'
    if ($PackageDirectory) {
        $inputPath = Join-Path $PackageDirectory ([IO.Path]::GetFileName($Path))
        [IO.File]::Copy((Get-Item -LiteralPath $inputPath).FullName, $package)
    } else {
        $url = "https://deb.debian.org/debian/pool/main/s/$Path"
        $original = [Net.ServicePointManager]::SecurityProtocol
        $client = New-Object Net.WebClient
        try {
            [Net.ServicePointManager]::SecurityProtocol = 3072 # TLS 1.2
            $client.DownloadFile($url, $package)
        } catch {
            throw "Could not download $url. Transfer the two packages and use -PackageDirectory. $_"
        } finally {
            $client.Dispose()
            [Net.ServicePointManager]::SecurityProtocol = $original
        }
    }
    if ((Get-DataSha256 ([IO.File]::ReadAllBytes($package))) -ne $Expected) {
        throw "Unexpected package SHA256 for $Path. No files extracted from this package."
    }
    return $package
}

# Verify the published Debian package hashes before invoking the extractor.
$work = Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString())
$null = New-Item -ItemType Directory -Path $work
try {
    foreach ($line in (Get-Content -LiteralPath (Join-Path $tools 'shim-packages.txt'))) {
        if ($line -notmatch '^([a-f0-9]{64})  (shim[-a-z0-9]+/[-a-z0-9_+.~]+\.deb)$') {
            throw 'Invalid shim package manifest.'
        }
        $hash = $Matches[1]
        $path = $Matches[2]
        $temp = Join-Path $work ([guid]::NewGuid().ToString())
        $null = New-Item -ItemType Directory -Path $temp
        $package = Get-VerifiedPackage $path $hash
        Expand-ArchiveMember $package '*'
        if ($path -like 'shim-signed/*') { $member = 'shimx64.efi.signed' }
        else { $member = 'mmx64.efi.signed' }
        $compressed = [IO.Directory]::GetFiles($temp, 'data.tar.*')
        if ($compressed.Length -eq 1) { Expand-ArchiveMember $compressed[0] '*' }
        $tar = Join-Path $temp 'data.tar'
        if ([IO.File]::Exists($tar)) { Expand-ArchiveMember $tar $member }
        if (![IO.File]::Exists((Join-Path $temp $member))) {
            throw "Expected $member after extracting $path. Found $([IO.Directory]::GetFiles($temp))."
        }
        [IO.File]::Move((Join-Path $temp $member), (Join-Path $work $member))
    }
    $pair = Get-ShimPair $work
    Copy-ShimFiles $destination $pair
    Write-Host "Verified shim and MokManager in $destination"
} finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
