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
