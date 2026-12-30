#Requires -Version 2.0
[CmdletBinding()]
param([string]$CertificatePath = '.\UefiSeven.cer')

$ErrorActionPreference = 'Stop'
. (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) 'Common.ps1')
$path = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($CertificatePath)
if ([IO.Path]::GetExtension($path) -ne '.cer' -or (Test-Path -LiteralPath $path)) {
    throw 'Choose a new .cer file. Keep your existing certificate for signing future builds.'
}

# CertEnroll ships with Windows 7. Keep the signing key in the user KSP.
$key = New-Object -ComObject X509Enrollment.CX509PrivateKey
$key.ProviderName = 'Microsoft Software Key Storage Provider'
$key.MachineContext = $false
$key.Length = 2048
$key.KeySpec = 0     # AT_NONE for a CNG key
$key.KeyUsage = 2    # NCRYPT_ALLOW_SIGNING_FLAG
$key.ExportPolicy = 0
$stream = [IO.File]::Open($path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
$created = $false
$installed = $false
try {
    $key.Create()
    $created = $true
    $name = New-Object -ComObject X509Enrollment.CX500DistinguishedName
    $name.Encode('CN=UefiSeven Secure Boot', 0)
    $request = New-Object -ComObject X509Enrollment.CX509CertificateRequestCertificate
    $request.InitializeFromPrivateKey(1, $key, '') # ContextUser
    $request.Subject = $name
    $request.Issuer = $name
    $request.NotBefore = (Get-Date).AddMinutes(-5)
    $request.NotAfter = (Get-Date).AddYears(10)
    $sha256 = New-Object -ComObject X509Enrollment.CObjectId
    $sha256.InitializeFromValue('2.16.840.1.101.3.4.2.1')
    $request.HashAlgorithm = $sha256

    $usage = New-Object -ComObject X509Enrollment.CX509ExtensionKeyUsage
    $usage.InitializeEncode(0x80) # digitalSignature
    $request.X509Extensions.Add($usage)
    $code = New-Object -ComObject X509Enrollment.CObjectId
    $code.InitializeFromValue('1.3.6.1.5.5.7.3.3')
    $oids = New-Object -ComObject X509Enrollment.CObjectIds
    $oids.Add($code)
    $eku = New-Object -ComObject X509Enrollment.CX509ExtensionEnhancedKeyUsage
    $eku.InitializeEncode($oids)
    $request.X509Extensions.Add($eku)
    $request.Encode()

    $enrollment = New-Object -ComObject X509Enrollment.CX509Enrollment
    $enrollment.InitializeFromRequest($request)
    $encoded = $enrollment.CreateRequest(1) # XCN_CRYPT_STRING_BASE64
    $der = [Convert]::FromBase64String($encoded)
    $stream.Write($der, 0, $der.Length)
    $stream.Flush()
    # Accept our own self-signed response into CurrentUser\My only.
    $enrollment.InstallResponse(2, $encoded, 1, '')
    $installed = $true
} finally {
    $stream.Dispose()
    if (!$installed) {
        [IO.File]::Delete($path)
        if ($created) { $key.Delete() }
    }
}
$cert = Read-PublicCertificate $path
Write-Host "Signing certificate in CurrentUser\My: $($cert.Thumbprint)"
Write-Host "Public certificate: $path"
Write-Host "Certificate SHA256: $(Get-CertificateFingerprint $cert)"
