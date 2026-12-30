#Requires -Version 2.0
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$ImagePath,
    [string]$CertificatePath = '.\UefiSeven.cer',
    [string]$OutputPath = '.\UefiSeven.signed.efi'
)

$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'Common.ps1')

$source = (Get-Item -LiteralPath $ImagePath).FullName
$target = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
if ([IO.Path]::GetExtension($target) -ne '.efi' -or (Test-Path -LiteralPath $target)) {
    throw 'Choose a new .efi output file. Signing in place is not supported.'
}

# Check the PE subsystem and certificate table before signing the same bytes.
$data = [IO.File]::ReadAllBytes($source)
if ($data.Length -lt 64 -or [BitConverter]::ToUInt16($data, 0) -ne 0x5A4D) {
    throw 'Expected a PE image.'
}
$pe = [BitConverter]::ToUInt32($data, 0x3c)
if ($pe -gt $data.Length - 264 -or [BitConverter]::ToUInt32($data, $pe) -ne 0x4550 -or
    [BitConverter]::ToUInt16($data, $pe + 24 + 68) -ne 10) {
    throw 'Expected an EFI application.'
}
$machine = [BitConverter]::ToUInt16($data, $pe + 4)
$magic = [BitConverter]::ToUInt16($data, $pe + 24)
if ($machine -eq 0x8664 -and $magic -eq 0x20b) { $directory = 112 }
elseif ($machine -eq 0x14c -and $magic -eq 0x10b) { $directory = 96 }
else { throw 'Expected an X64 or IA32 EFI application.' }
if ([BitConverter]::ToUInt64($data, $pe + 24 + $directory + 4 * 8) -ne 0) {
    throw 'The image already has a signature table. Use an unsigned build of UefiSeven.'
}

$cert = Read-PublicCertificate $CertificatePath
$key = Get-Item -LiteralPath "Cert:\CurrentUser\My\$($cert.Thumbprint)"
if (!$key.HasPrivateKey) { throw 'The signing key is missing from CurrentUser\My.' }

$temp = Join-Path ([IO.Path]::GetDirectoryName($target)) "$([guid]::NewGuid()).efi"
try {
    [IO.File]::WriteAllBytes($temp, $data)
    # Use the built-in Windows PE SIP. Only the separate KEK update needs SignTool.
    $file = [Management.Automation.WildcardPattern]::Escape($temp)
    $null = Set-AuthenticodeSignature -FilePath $file -Certificate $key -HashAlgorithm SHA256 -IncludeChain Signer
    # Local firmware trust is separate from the Windows trusted root store.
    $signature = Get-AuthenticodeSignature -FilePath $file
    if ($signature.SignerCertificate.Thumbprint -ne $cert.Thumbprint -or
        $signature.Status -eq 'HashMismatch') {
        throw 'Failed to confirm the embedded signature.'
    }
    [IO.File]::Move($temp, $target)
} finally {
    if ([IO.File]::Exists($temp)) { [IO.File]::Delete($temp) }
}
Get-Item -LiteralPath $target
