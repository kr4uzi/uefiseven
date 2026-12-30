#Requires -Version 5.1
# Run from a scratch directory with an unsigned X64 UefiSeven.efi. Exercise the
# real Windows key store, SignTool and EFI formatter, but never access firmware.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$ImagePath)

$ErrorActionPreference = 'Stop'
$tools = Join-Path $PSScriptRoot '..\SecureBoot'
$new = Join-Path $tools 'New-UefiSevenKey.ps1'
$sign = Join-Path $tools 'Sign-UefiSeven.ps1'
$prepare = Join-Path $tools 'Prepare-UefiSevenEnrollment.ps1'
$install = Join-Path $tools 'Install-UefiSevenKey.ps1'
. "$tools\Common.ps1"
Import-Module SecureBoot
Add-Type -AssemblyName System.Security

function Expect-Failure([string]$Pattern, [scriptblock]$Action) {
    try { & $Action } catch {
        if ($_.Exception.Message -match $Pattern) { return }
        throw
    }
    throw "Expected failure matching $Pattern"
}

$state = @{ Mode = 0; Writes = 0; DropOld = $false; Ignore = $false }
function Get-WmiObject($Class, $Filter) {
    if ($Class -ne 'Win32_Volume' -or $Filter -ne "DriveLetter='$($drive):'") { throw 'Wrong volume' }
    [pscustomobject]@{ FileSystem = $state.FileSystem }
}

function Get-SecureBootUEFI($Name) {
    switch ($Name) {
        SetupMode { $bytes = [byte[]]@($state.Mode) }
        db { $bytes = $state.Db }
        KEK { $bytes = $state.Kek }
        default { throw "Unexpected read of $Name" }
    }
    [pscustomobject]@{ Bytes = $bytes }
}

function Set-SecureBootUEFI($Name, $Content, $Time, [switch]$AppendWrite, $SignedFilePath) {
    if ($Name -cne 'db' -or !$AppendWrite -or !$Time) { throw 'Expected only a timed db append' }
    if ($state.Mode -eq 0) {
        $payload = [IO.File]::ReadAllBytes(($SignedFilePath -replace '\.p7$', ''))
        $info = [Security.Cryptography.Pkcs.ContentInfo]::new($payload)
        $cms = [Security.Cryptography.Pkcs.SignedCms]::new($info, $true)
        # SignTool /p7ce DetachedSignedData emits the bare SignedData required
        # for db updates. Only the .NET test verifier needs a CMS ContentInfo
        # envelope (signedData OID 1.2.840.113549.1.7.2 and explicit tag 0).
        $raw = [IO.File]::ReadAllBytes($SignedFilePath)
        $n = $raw.Length
        if ($n -lt 256 -or $n -gt 65520) { throw 'Unexpected test signature size' }
        $header = [byte[]]@(
            0x30, 0x82, (($n + 15) -shr 8), (($n + 15) -band 255),
            0x06, 0x09, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x07, 0x02,
            0xa0, 0x82, ($n -shr 8), ($n -band 255)
        )
        $cms.Decode([byte[]]($header + $raw))
        $cms.CheckSignature($true)
        if ($cms.SignerInfos[0].Certificate.Thumbprint -ne $state.Thumbprint) { throw 'Wrong KEK' }
    } elseif ($SignedFilePath) { throw 'Unexpected KEK signature' }
    $state.Writes++
    if ($state.Ignore) { return }
    if ($state.DropOld) { $state.Db = @() }
    $state.Db = [byte[]]($state.Db + $Content)
}

$dir = (Get-Location).Path
$cer = Join-Path $dir 'UefiSeven.cer'
$signed = Join-Path $dir 'UefiSeven.signed.efi'
$temp = Join-Path $dir ([guid]::NewGuid().ToString())
$null = New-Item -ItemType Directory -Path $temp
$keys = @()
try {
    $hash = (Get-FileHash -LiteralPath $ImagePath).Hash
    & $new
    $public = Read-PublicCertificate $cer
    $keys += $public.Thumbprint
    if ($public.HasPrivateKey) { throw 'Expected public DER' }
    $local = Get-Item -LiteralPath "Cert:\CurrentUser\My\$($public.Thumbprint)"
    $rsa = [Security.Cryptography.X509Certificates.RSACertificateExtensions]::GetRSAPrivateKey($local)
    if ($rsa.KeySize -ne 2048 -or $rsa.Key.ExportPolicy -ne 0) { throw 'Incorrect key policy' }
    $rsa.Dispose()
    if ($public.SignatureAlgorithm.Value -ne '1.2.840.113549.1.1.11' -or
        $public.Extensions['2.5.29.15'].KeyUsages -ne 'DigitalSignature' -or
        $public.Extensions['2.5.29.37'].EnhancedKeyUsages[0].Value -ne '1.3.6.1.5.5.7.3.3') {
        throw 'Expected RSA/SHA256 code signing certificate'
    }
    if ((Get-CertificateFingerprint $public) -cne (Get-FileHash $cer).Hash) { throw 'Invalid SHA256' }
    if (Test-Path "Cert:\CurrentUser\Root\$($public.Thumbprint)") { throw 'Unexpected root trust' }
    Expect-Failure 'new .cer' { & $new }
    Expect-Failure 'PE image' { & $sign -ImagePath $cer }
    Expect-Failure 'new .efi' { & $sign -ImagePath $ImagePath -OutputPath $ImagePath }
    & $sign -ImagePath $ImagePath
    Expect-Failure 'new .efi' { & $sign -ImagePath $ImagePath }
    Expect-Failure 'already has' { & $sign -ImagePath $signed -OutputPath "$temp\again.efi" }
    if ((Get-FileHash -LiteralPath $ImagePath).Hash -ne $hash) { throw 'Input changed' }

    & "$PSScriptRoot\test_mok.ps1" $tools $public $cer $temp

    $kekFile = Join-Path $temp 'Test KEK.cer'
    & $new -CertificatePath $kekFile
    $state.Thumbprint = (Read-PublicCertificate $kekFile).Thumbprint
    $keys += $state.Thumbprint
    # A PSDrive maps the staging script's drive letter into our temp directory.
    $drive = 90..68 | ForEach-Object { [string][char]$_ } |
        Where-Object { !(Get-PSDrive -Name $_ -ErrorAction SilentlyContinue) } | Select-Object -First 1
    $null = New-PSDrive -Name $drive -PSProvider FileSystem -Root $temp -Scope Local
    try {
        $state.FileSystem = 'NTFS'
        Expect-Failure 'FAT' { & $prepare -DriveLetter $drive }
        $state.FileSystem = 'FAT32'
        & $prepare -DriveLetter $drive -RestartToFirmware -WhatIf
        if (Test-Path "$temp\UefiSeven.cer") { throw 'WhatIf wrote the certificate' }
        & $prepare -DriveLetter $drive
        & $prepare -DriveLetter $drive
        if ((Get-FileHash "$temp\UefiSeven.cer").Hash -ne (Get-FileHash $cer).Hash) { throw 'Incorrect USB copy' }
        Expect-Failure 'different certificate' { & $prepare -DriveLetter $drive -CertificatePath $kekFile }

        # Exercise the real package verifier, signed image and staging command.
        # The staging PSDrive is a directory on the runner's NTFS disk.
        # Substitute only its volume metadata. The WinPE test uses real DriveInfo.
        function Get-TestDriveInfo([string]$Root) {
            if ($Root.TrimEnd('\') -ne $temp) { throw 'Wrong staging directory' }
            [pscustomobject]@{ IsReady = $state.Ready; DriveFormat = $state.FileSystem }
        }
        Set-Alias -Scope Local -Name Get-MokDriveInfo -Value Get-TestDriveInfo
        $request = Join-Path $tools 'Request-UefiSevenMok.ps1'
        $getShim = Join-Path $tools 'Get-UefiSevenShim.ps1'
        $line = Get-Content "$tools\shim-packages.txt" | Select-Object -First 1
        $package = Join-Path $temp ([IO.Path]::GetFileName(($line -split '  ')[1]))
        [IO.File]::WriteAllBytes($package, [byte[]]@(1,2,3))
        Expect-Failure 'package SHA256' { & $getShim -PackageDirectory $temp }
        & $getShim
        $null = New-Item -ItemType Directory -Path "$temp\EFI\Microsoft\Boot" -Force
        $manager = "$temp\EFI\Microsoft\Boot\bootmgfw.efi"
        $argsMok = @{ DriveLetter = $drive; StageOnly = $true; Confirm = $false }
        $state.Ready = $true
        Expect-Failure 'mounted FAT32' { & $request @argsMok } # No boot manager
        [IO.File]::WriteAllBytes($manager, [byte[]]@(5,6))
        $state.Ready = $false
        Expect-Failure 'mounted FAT32' { & $request @argsMok }
        $state.Ready = $true
        $state.FileSystem = 'NTFS'
        Expect-Failure 'mounted FAT32' { & $request @argsMok }
        $state.FileSystem = 'FAT32'
        Expect-Failure 'selected certificate' { & $request @argsMok -CertificatePath $kekFile }
        & $request @argsMok -WhatIf
        if (Test-Path "$temp\EFI\UefiSeven\shimx64.efi") { throw 'WhatIf staged shim' }
        & $request @argsMok
        & $request @argsMok
        $options = "$temp\EFI\UefiSeven\options.csv"
        if ((Test-Path "$temp\EFI\UefiSeven\grubx64.efi") -or
            [Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($options)) -cne 'UefiSeven.efi,' -or
            (Get-FileHash "$temp\EFI\UefiSeven\UefiSeven.efi").Hash -cne (Get-FileHash $signed).Hash -or
            (Get-FileHash "$temp\EFI\UefiSeven\shimx64.efi").Hash -cne (Get-FileHash .\shim\shimx64.efi.signed).Hash -or
            (Get-FileHash "$temp\EFI\UefiSeven\mmx64.efi").Hash -cne (Get-FileHash .\shim\mmx64.efi.signed).Hash -or
            (Get-FileHash "$temp\EFI\UefiSeven\UefiSeven.cer").Hash -cne (Get-FileHash $cer).Hash -or
            [IO.File]::ReadAllBytes($manager)[0] -ne 5) { throw 'Incorrect MOK staging' }
        [IO.File]::WriteAllBytes($options, [byte[]]@(0))
        Expect-Failure 'Different file' { & $request @argsMok }
        if ([IO.File]::ReadAllBytes($options).Length -ne 1) { throw 'Overwrote existing options.csv' }
        [IO.File]::Delete($options)
        Expect-Failure 'StageOnly cannot change firmware boot order' { & $request @argsMok -RegisterShim }
        & $request @argsMok
        if ([Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($options)) -cne 'UefiSeven.efi,') {
            throw 'Missing options.csv was not restored'
        }
        [IO.File]::WriteAllBytes("$dir\shim\mmx64.efi.signed", [byte[]]@(0))
        Expect-Failure 'Unexpected SHA256' { & $request @argsMok }
    } finally {
        Remove-PSDrive -Name $drive
    }

    $owner = [guid]::NewGuid()
    $state.Kek = (Format-SecureBootUEFI -Name KEK -SignatureOwner $owner -FormatWithCert -CertificateFilePath $kekFile).Content
    $old = (Format-SecureBootUEFI -Name db -SignatureOwner $owner -Algorithm SHA256 -Hash ('01' * 32)).Content
    $state.Db = [byte[]]$old
    if (& $install -CheckOnly) { throw 'False match' }
    Expect-Failure 'User Mode' { & $install -Confirm:$false }
    Expect-Failure 'separate KEK' { & $install -KekThumbprint $public.Thumbprint -Confirm:$false }
    & $install -KekThumbprint $state.Thumbprint -WhatIf
    if ($state.Writes) { throw 'Unexpected firmware write' }
    & $install -KekThumbprint $state.Thumbprint -Confirm:$false
    & $install -Confirm:$false
    if ($state.Writes -ne 1 -or !(& $install -CheckOnly)) { throw 'Expected one authenticated append' }

    # Exercise the symbol-server fallback even on a runner with the SDK.
    # Set-SecureBootUEFI above verifies the real detached signature and signer.
    & {
        function No-SdkSignTool { return $null }
        Set-Alias -Scope Local -Name Find-SdkSignTool -Value No-SdkSignTool
        $state.Db = [byte[]]$old
        $state.Writes = 0
        & {
            function Bad-SignToolDownload { return ,([byte[]]@(1, 2, 3)) }
            Set-Alias -Scope Local -Name Get-SignToolDownload -Value Bad-SignToolDownload
            & $install -KekThumbprint $state.Thumbprint -WhatIf
            Expect-Failure 'Unexpected SignTool SHA256' { & $install -KekThumbprint $state.Thumbprint -Confirm:$false }
            if ($state.Writes) { throw 'Invalid SignTool download allowed a firmware write' }
        }
        & $install -KekThumbprint $state.Thumbprint -Confirm:$false
        if ($state.Writes -ne 1 -or !(& $install -CheckOnly)) { throw 'Downloaded SignTool failed' }
        Write-Host 'Verified the detached KEK signature from the downloaded SignTool.'
    }

    $state.Mode = 1
    $state.Db = [byte[]]@(0, 1)
    Expect-Failure 'Truncated' { & $install -Confirm:$false }
    $state.Db = [byte[]]::new(28)
    Expect-Failure 'Invalid EFI' { & $install -Confirm:$false }
    if ($state.Writes -ne 1) { throw 'Invalid db was modified' }
    $state.Db = [byte[]]$old
    $state.Ignore = $true
    Expect-Failure 'did not retain' { & $install -Confirm:$false }
    $state.Ignore = $false
    $state.DropOld = $true
    Expect-Failure 'existing entry is missing' { & $install -Confirm:$false }
    $state.DropOld = $false
    $state.Db = [byte[]]$old
    & $install -Confirm:$false
    if (!(& $install -CheckOnly)) { throw 'Setup Mode append failed' }
    Write-Host 'Signing and simulated firmware checks passed.'
} finally {
    foreach ($id in $keys) { Remove-Item -LiteralPath "Cert:\CurrentUser\My\$id" -DeleteKey }
    Remove-Item -LiteralPath $temp -Recurse -Force
}
