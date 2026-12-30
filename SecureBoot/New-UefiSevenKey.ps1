#Requires -Version 5.1
[CmdletBinding()]
param([string]$CertificatePath = '.\UefiSeven.cer')

$ErrorActionPreference = 'Stop'
$path = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($CertificatePath)
if ([IO.Path]::GetExtension($path) -ne '.cer' -or (Test-Path -LiteralPath $path)) {
    throw 'Choose a new .cer file. Keep your existing certificate for signing future builds.'
}

# Only the public DER certificate leaves the current user's personal store.
$cert = New-SelfSignedCertificate -Subject 'CN=UefiSeven Secure Boot' `
    -Type CodeSigningCert -KeyAlgorithm RSA -KeyLength 2048 -HashAlgorithm SHA256 `
    -Provider 'Microsoft Software Key Storage Provider' -KeyExportPolicy NonExportable `
    -CertStoreLocation 'Cert:\CurrentUser\My' -NotAfter (Get-Date).AddYears(10)
try {
    Export-Certificate -Cert $cert -Type CERT -FilePath $path -NoClobber | Out-Null
} catch {
    Remove-Item -LiteralPath "Cert:\CurrentUser\My\$($cert.Thumbprint)" -DeleteKey
    throw
}
Write-Host "Signing certificate in CurrentUser\My: $($cert.Thumbprint)"
Get-FileHash -LiteralPath $path -Algorithm SHA256 | Format-List Path, Hash
