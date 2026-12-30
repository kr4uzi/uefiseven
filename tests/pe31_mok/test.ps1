# Only for the disposable x64 WinPE guest built by run.py.
# Nothing replaces BCDEdit, DriveInfo or the firmware APIs.
param([string]$Mode)
$ErrorActionPreference = 'Stop'
try {
    $root = 'S:\PS2Test'
    if ($env:SystemRoot -ine 'X:\Windows' -or ([IO.DriveInfo]'S').VolumeLabel -ine 'TestESP' -or
        $PSVersionTable.PSVersion.Major -ne 2 -or [IntPtr]::Size -ne 8) { throw 'Unexpected guest' }
    Write-Output ("PowerShell {0}, CLR {1}" -f $PSVersionTable.PSVersion, [Environment]::Version)
    . "$root\Common.ps1"
    . "$root\Mok.ps1"
    $script = "$root\Request-UefiSevenMok.ps1"
    $cer = "$root\UefiSeven.cer"
    $enrolled = & $script -CertificatePath $cer -CheckOnly
    if ($Mode -eq 'Register') {
        if ($enrolled) { throw 'Signer already enrolled' }
        # Answer only the two password prompts with the per-run test input.
        $global:answers = 0
        function Read-Host([string]$Prompt, [switch]$AsSecureString) {
            if (!$AsSecureString -or $Prompt -notmatch 'one-time' -or $global:answers -ge 2) {
                throw 'Unexpected prompt'
            }
            $global:answers++
            $password = New-Object Security.SecureString
            foreach ($c in '@PASSWORD@'.ToCharArray()) { $password.AppendChar($c) }
            $password.MakeReadOnly()
            return $password
        }
        & $script -CertificatePath $cer -DriveLetter S -ShimDirectory $root -ImagePath "$root\UefiSeven.signed.efi" -RegisterShim -Confirm:$false
        $expected = New-MokSignatureList (Read-PublicCertificate $cer)
        $pending = Read-MokVariable 'MokNew'
        if ($global:answers -ne 2 -or (Read-MokVariable 'MokAuth').Length -ne 32 -or
            [Convert]::ToBase64String($pending) -cne [Convert]::ToBase64String($expected)) {
            throw 'Missing or incorrect MOK request'
        }
        Write-Output 'PS2_REQUEST_PENDING_OK'
    } elseif ($Mode -eq 'Verify') {
        if (!$enrolled) { throw 'CheckOnly could not see the enrolled certificate' }
        Assert-MokReady
        Write-Output 'PS2_CHECKONLY_AFTER_OK'
    } else { throw 'Invalid phase' }

    $path = '\EFI\UefiSeven\shimx64.efi'
    $fw = Invoke-BcdEdit /enum firmware
    if ([regex]::Matches($fw, [regex]::Escape($path), [Text.RegularExpressions.RegexOptions]::IgnoreCase).Count -ne 1) {
        throw "Expected exactly one shim entry. $fw"
    }
    $mgr = Invoke-BcdEdit /enum '{fwbootmgr}'
    if ($mgr -notmatch 'displayorder\s+(\{[a-f0-9-]{36}\})') { throw "Unexpected order. $mgr" }
    $id = $Matches[1]
    $entry = Invoke-BcdEdit /enum $id
    if ($entry -notmatch [regex]::Escape($path) -or $entry -notmatch 'partition=S:') {
        throw "Wrong first firmware entry. $entry"
    }
    if ($Mode -eq 'Register') {
        [IO.File]::WriteAllText("$root\registered.txt", $id)
    } elseif ($id -ne [IO.File]::ReadAllText("$root\registered.txt")) {
        throw 'Firmware identifier changed'
    }
    try {
        Register-ShimBootEntry 'S'
        throw 'Unexpected duplicate registration'
    } catch {
        if ($_.Exception.Message -notlike 'A shim entry already exists.*') { throw }
    }
    if ((Invoke-BcdEdit /enum firmware) -ne $fw) { throw 'Duplicate attempt changed the boot list' }
    Write-Output "UEFISEVEN_PS2_BCD_OK $Mode $id $path"
    exit 0
} catch {
    Write-Output $_.Exception.ToString()
    Write-Output $_.InvocationInfo.PositionMessage
    exit 1
}
