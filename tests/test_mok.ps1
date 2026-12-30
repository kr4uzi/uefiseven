# The caller created real test certificates and loaded the SecureBoot module.
# No firmware APIs or external boot configuration commands run in this test.
[CmdletBinding()]
param($Tools, $Certificate, $Cer, $Temp)
$ErrorActionPreference = 'Stop'
. "$Tools\Common.ps1"
. "$Tools\Mok.ps1"
Initialize-FirmwareAccess
$vars = @{ SecureBoot = [byte[]]@(1); SetupMode = [byte[]]@(0) }
$sim = @{ Writes = 0; Fail = ''; Bcd = @(); Replace = $false }
function Read-MokVariable($Name) { return ,$vars[$Name] }
function Write-MokVariable($Name, [byte[]]$Value) {
    if ($Name -cnotin 'MokNew','MokAuth') { throw "Unexpected write to $Name" }
    $sim.Writes++
    if ($Name -eq $sim.Fail) {
        if ($sim.Replace) { $vars.MokNew = [byte[]]@(99) }
        throw 'Mock firmware error'
    }
    if (!$Value.Length) { $vars.Remove($Name) } else { $vars[$Name] = $Value }
}
$id = '{aabbccdd-1111-2222-3333-444455556666}'
function Invoke-BcdEdit {
    $sim.Bcd += ($args -join ' ')
    if ($args[0] -eq '/copy') { return "OK $id" }
    if ($args[2] -eq $sim.Fail -and $sim.Fail) { throw 'Mock BCD error' }
}
$list = New-MokSignatureList $Certificate
$owner = '605dab50-e046-4300-abb6-3dd810dd8b23'
$expected = (Format-SecureBootUEFI -Name db -FormatWithCert -CertificateFilePath $Cer -SignatureOwner $owner).Content
if ([Convert]::ToBase64String($list) -cne [Convert]::ToBase64String($expected)) { throw 'Incorrect MokNew' }
$plain = 'ExampleOnly248'
$password = ConvertTo-SecureString $plain -AsPlainText -Force
try { $auth = [UefiSeven.Firmware]::Authenticate($list, $password) }
finally { $password.Dispose() }
$reference = Get-DataSha256 ([byte[]]($list + [Text.Encoding]::Unicode.GetBytes($plain)))
if ([BitConverter]::ToString($auth).Replace('-', '') -cne $reference) { throw 'Incorrect MokAuth' }
Expect-Failure '12 to 64' { [UefiSeven.Firmware]::Authenticate($list, (ConvertTo-SecureString 'short' -AsPlainText -Force)) }
Expect-Failure 'Only pending' { [UefiSeven.Firmware]::WriteRequest('db', $list) }

$vars.SecureBoot[0] = 0
Expect-Failure 'active UEFI' { Submit-MokRequest $list $auth }
$vars.SecureBoot[0] = 1
$vars.MokAuth = [byte[]]@(1)
Expect-Failure 'Found MokAuth' { Submit-MokRequest $list $auth }
if ($sim.Writes -or $vars.MokAuth[0] -ne 1) { throw 'Existing request changed' }
$vars.Remove('MokAuth')
$sim.Fail = 'MokAuth'
Expect-Failure 'Mock firmware' { Submit-MokRequest $list $auth }
if ($vars.MokNew -or $vars.MokAuth) { throw 'Incomplete rollback' }
$sim.Replace = $true
Expect-Failure 'Mock firmware' { Submit-MokRequest $list $auth }
if ($vars.MokNew[0] -ne 99) { throw 'Unrelated request deleted' }
$vars.Remove('MokNew')
$sim.Fail = ''
Submit-MokRequest $list $auth
if (!$vars.MokNew -or !$vars.MokAuth -or (Test-MokCertificate $Certificate)) { throw 'Pending request was treated as enrolled' }
# Only synthetic test material crosses to OVMF. Never export a real password.
$pending = foreach ($name in 'MokNew', 'MokAuth') {
    @{ name = $name; guid = $owner; attr = 7; data = [BitConverter]::ToString($vars[$name]).Replace('-', '') }
}
@{ version = 2; variables = $pending } | ConvertTo-Json -Depth 4 | Set-Content -Encoding ASCII .\pending.json
$vars.MokListRT = $vars.MokNew
if (!(Test-MokCertificate $Certificate)) { throw 'MOK not found' }

$folder = Join-Path $Temp 'conflicts\UefiSeven'
$files = @{ 'UefiSeven.cer' = $Certificate.RawData; 'UefiSeven.efi' = [byte[]]@(1,2,3) }
Copy-ShimFiles $folder $files
Copy-ShimFiles $folder $files
$files['UefiSeven.efi'] = [byte[]]@(8,9)
Expect-Failure 'Different file' { Copy-ShimFiles $folder $files }
if ([IO.File]::ReadAllBytes("$folder\UefiSeven.efi")[0] -ne 1) { throw 'Overwrote existing file' }

Register-ShimBootEntry 'S'
if ($sim.Bcd[2] -cne "/set $id device partition=S:" -or
    $sim.Bcd[3] -cne "/set $id path \EFI\UefiSeven\shimx64.efi" -or
    $sim.Bcd[4] -cne "/set {fwbootmgr} displayorder $id /addfirst") { throw 'Incorrect boot entry' }
$sim.Fail = 'path'
Expect-Failure 'Mock BCD' { Register-ShimBootEntry 'S' }
if ($sim.Bcd[-1] -cne "/delete $id") { throw 'Orphan boot entry' }
Write-Host 'MOK request format, rollback, simulated enrollment and boot entry tests passed.'
