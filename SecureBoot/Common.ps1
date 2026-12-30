# Shared by the Windows PowerShell signing and enrollment commands.
function Read-PublicCertificate([string]$Path) {
    $data = [IO.File]::ReadAllBytes((Get-Item -LiteralPath $Path).FullName)
    if ([Security.Cryptography.X509Certificates.X509Certificate2]::GetCertContentType($data) -ne 'Cert') {
        throw 'Expected a public .cer file.'
    }
    $cert = New-Object Security.Cryptography.X509Certificates.X509Certificate2 -ArgumentList (,$data)
    if ([Convert]::ToBase64String($cert.RawData) -cne [Convert]::ToBase64String($data)) {
        throw 'Expected one DER-encoded certificate.'
    }
    return $cert
}

function Get-CertificateFingerprint($Certificate) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash($Certificate.RawData)).Replace('-', '') }
    finally { $sha.Clear() }
}

function Invoke-SignTool {
    # Use the SDK installation, including when running as administrator.
    $bin = [Environment]::GetFolderPath('ProgramFilesX86') + '\Windows Kits\10\bin'
    $tool = Get-ChildItem -Path "$bin\10.*\x64\signtool.exe" -File -ErrorAction SilentlyContinue |
        Sort-Object { [version]$_.Directory.Parent.Name } -Descending | Select-Object -First 1
    if (!$tool) { throw 'Install the Windows SDK Signing Tools for Desktop Apps.' }
    & $tool.FullName sign /fd SHA256 @args
    if ($LASTEXITCODE -ne 0) { throw "SignTool failed with exit code $LASTEXITCODE." }
}
