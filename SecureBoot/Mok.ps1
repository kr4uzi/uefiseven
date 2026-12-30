# Helpers shared by the request script and the in-memory tests.
function Read-MokVariable([string]$Name) {
    return ,([UefiSeven.Firmware]::Read($Name))
}

function Write-MokVariable([string]$Name, [byte[]]$Value) {
    [UefiSeven.Firmware]::WriteRequest($Name, $Value)
}

function New-MokSignatureList($Certificate) {
    # One EFI_SIGNATURE_LIST with one DER X.509 signature and no header.
    $type = [guid]'a5c059a1-94e4-4aa7-87b5-ab155c2bf072'
    $owner = [guid]'605dab50-e046-4300-abb6-3dd810dd8b23'
    $length = $Certificate.RawData.Length
    return ,([byte[]]($type.ToByteArray() + [BitConverter]::GetBytes([int](44 + $length)) +
        [BitConverter]::GetBytes([int]0) + [BitConverter]::GetBytes([int](16 + $length)) +
        $owner.ToByteArray() + $Certificate.RawData))
}

function Test-MokCertificate($Certificate) {
    $list = Read-MokVariable 'MokListRT'
    if (!$list) { return $false }
    return (@(Read-Signatures $list) -ccontains (Get-CertificateEntry $Certificate))
}

function Assert-MokReady {
    $secure = Read-MokVariable 'SecureBoot'
    $setup = Read-MokVariable 'SetupMode'
    if ($secure.Length -ne 1 -or $secure[0] -ne 1 -or $setup.Length -ne 1 -or $setup[0] -ne 0) {
        throw 'Expected active UEFI Secure Boot in User Mode.'
    }
    foreach ($name in 'MokNew', 'MokAuth', 'MokDel', 'MokDelAuth', 'MokSB', 'MokDB', 'MokPW',
                      'MokXNew', 'MokXAuth', 'MokXDel', 'MokXDelAuth', 'MokSBStateRT') {
        if ($null -ne (Read-MokVariable $name)) {
            throw "Found $name. Review existing shim settings or pending requests first."
        }
    }
}

function Submit-MokRequest([byte[]]$List, [byte[]]$Auth) {
    Assert-MokReady
    $values = @{ MokNew = $List; MokAuth = $Auth }
    $written = @()
    try {
        foreach ($name in 'MokNew', 'MokAuth') {
            if ($null -ne (Read-MokVariable $name)) { throw "Pending request at $name." }
            Write-MokVariable $name $values[$name]
            $written += $name
            $actual = Read-MokVariable $name
            if (!$actual -or [Convert]::ToBase64String($actual) -cne [Convert]::ToBase64String($values[$name])) {
                throw "Firmware did not retain $name. Review the request before restarting."
            }
        }
    } catch {
        # Delete only our own unchanged values, with the authenticator first.
        foreach ($name in 'MokAuth', 'MokNew') {
            if ($written -notcontains $name) { continue }
            $actual = Read-MokVariable $name
            if ($actual -and [Convert]::ToBase64String($actual) -ceq [Convert]::ToBase64String($values[$name])) {
                Write-MokVariable $name ([byte[]]@())
            }
        }
        throw
    }
}

# Win32_Volume can omit a mounted EFI System Partition in WinPE.
function Get-MokDriveInfo([string]$Root) {
    return [IO.DriveInfo]$Root
}

function Invoke-BcdEdit {
    $output = & "$env:SystemRoot\System32\bcdedit.exe" @args
    if ($LASTEXITCODE -ne 0) { throw "BCDEdit failed: $output" }
    return ($output -join ' ')
}

function Register-ShimBootEntry([string]$DriveLetter) {
    $path = '\EFI\UefiSeven\shimx64.efi'
    if ((Invoke-BcdEdit /enum firmware) -match [regex]::Escape($path)) {
        throw 'A shim entry already exists. Select it in the firmware boot menu.'
    }
    $copy = Invoke-BcdEdit /copy '{bootmgr}' /d 'UefiSeven (shim)'
    if ($copy -notmatch '\{[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}\}') {
        throw "Cannot identify new boot entry. Inspect bcdedit /enum firmware. $copy"
    }
    $id = $Matches[0]
    try {
        $null = Invoke-BcdEdit /set $id device "partition=$($DriveLetter):"
        $null = Invoke-BcdEdit /set $id path $path
        $null = Invoke-BcdEdit /set '{fwbootmgr}' displayorder $id /addfirst
    } catch {
        $null = Invoke-BcdEdit /delete $id
        throw
    }
    Write-Host "Registered UefiSeven (shim) first in firmware boot order. Keep this ID for removal: $id"
}

function Copy-ShimFiles([string]$Folder, [hashtable]$Files) {
    # Preflight every destination before creating anything. Refuse to
    # overwrite an existing installation or mix files from different builds.
    foreach ($name in $Files.Keys) {
        $path = [IO.Path]::Combine($Folder, $name)
        if ([IO.File]::Exists($path) -and
            (Get-DataSha256 ([IO.File]::ReadAllBytes($path))) -ne (Get-DataSha256 $Files[$name])) {
            throw "Different file already present at $path."
        }
    }
    $null = [IO.Directory]::CreateDirectory($Folder)
    foreach ($name in $Files.Keys) {
        $path = [IO.Path]::Combine($Folder, $name)
        if (![IO.File]::Exists($path)) {
            $stream = [IO.File]::Open($path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
            try { $stream.Write($Files[$name], 0, $Files[$name].Length) }
            finally { $stream.Dispose() }
        }
        if ((Get-DataSha256 ([IO.File]::ReadAllBytes($path))) -ne (Get-DataSha256 $Files[$name])) {
            throw "Failed to verify $path."
        }
    }
}

function Get-ShimPair([string]$Directory) {
    # Extracted from the packages pinned in shim-packages.txt. Use the
    # same pair for online and offline installs. Do not mix shim releases.
    $hashes = @{
        'shimx64.efi.signed' = 'e103c5d02657879f141b086ed703584d28bb9e2721b423333be085ee1b4d397b'
        'mmx64.efi.signed' = '30ea13138310f0819c1d875fcf3a6cdce8a1607cfd7578053a2df894a41630ae'
    }
    $pair = @{}
    foreach ($name in $hashes.Keys) {
        $file = (Get-Item -LiteralPath (Join-Path $Directory $name)).FullName
        $bytes = [IO.File]::ReadAllBytes($file)
        if ((Get-DataSha256 $bytes) -ne $hashes[$name]) { throw "Unexpected SHA256 for $name." }
        $pair[$name] = $bytes
    }
    return $pair
}

function Get-ShimFiles([string]$Directory, [string]$ImagePath, $Certificate) {
    $image = (Get-Item -LiteralPath $ImagePath).FullName
    $data = [IO.File]::ReadAllBytes($image)
    $pe = [BitConverter]::ToUInt32($data, 0x3c)
    if ($pe -gt $data.Length - 264 -or [BitConverter]::ToUInt32($data, $pe) -ne 0x4550 -or
        [BitConverter]::ToUInt16($data, $pe + 4) -ne 0x8664 -or
        [BitConverter]::ToUInt16($data, $pe + 24 + 68) -ne 10) { throw 'Expected an X64 EFI application.' }
    $sections = [BitConverter]::ToUInt16($data, $pe + 6)
    $start = $pe + 24 + [BitConverter]::ToUInt16($data, $pe + 20)
    $sbat = $false
    for ($i = $start; $i -lt $start + 40 * $sections; $i += 40) {
        if ($i + 40 -gt $data.Length) { throw 'Truncated PE section table.' }
        if ([Text.Encoding]::ASCII.GetString($data, $i, 8).TrimEnd([char]0) -eq '.sbat') { $sbat = $true }
    }
    if (!$sbat) { throw 'Missing .sbat. Rebuild with build_uefiseven.sh before signing.' }
    $sig = Get-AuthenticodeSignature -FilePath ([Management.Automation.WildcardPattern]::Escape($image))
    if ($sig.SignerCertificate.Thumbprint -ne $Certificate.Thumbprint -or $sig.Status -eq 'HashMismatch' -or
        (Get-DataSha256 $data) -ne (Get-DataSha256 ([IO.File]::ReadAllBytes($image)))) {
        throw 'Expected UefiSeven signed by the selected certificate.'
    }
    $pair = Get-ShimPair $Directory
    return @{
        'shimx64.efi' = $pair['shimx64.efi.signed']
        'mmx64.efi' = $pair['mmx64.efi.signed']
        'UefiSeven.efi' = $data
        # Shim reads the first UTF-16LE field beside shimx64.efi.
        'options.csv' = [Text.Encoding]::Unicode.GetBytes('UefiSeven.efi,')
        'UefiSeven.cer' = $Certificate.RawData
    }
}
