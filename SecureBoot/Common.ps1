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

function Get-DataSha256([byte[]]$Data) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash($Data)).Replace('-', '') }
    finally { $sha.Clear() }
}

function Get-CertificateFingerprint($Certificate) {
    return Get-DataSha256 $Certificate.RawData
}

$uefiSevenDirectory = Split-Path -Parent $MyInvocation.MyCommand.Path
function Initialize-FirmwareAccess {
    if (!('UefiSeven.Firmware' -as [type])) {
        $source = Join-Path $uefiSevenDirectory 'Firmware.cs'
        Add-Type -TypeDefinition ([IO.File]::ReadAllText($source))
    }
}

# EFI_SIGNATURE_LIST can hold multiple signatures, each with its own owner GUID.
# Compare the type and the complete payload, independent of the enrolling owner.
function Read-Signatures([byte[]]$Bytes) {
    $offset = 0
    while ($offset -lt $Bytes.Length) {
        if ($Bytes.Length - $offset -lt 28) { throw 'Truncated EFI signature list.' }
        $type = New-Object System.Guid -ArgumentList (,[byte[]]$Bytes[$offset..($offset + 15)])
        $size = [BitConverter]::ToUInt32($Bytes, $offset + 16)
        $header = [BitConverter]::ToUInt32($Bytes, $offset + 20)
        $step = [BitConverter]::ToUInt32($Bytes, $offset + 24)
        $entries = [long]$size - 28 - $header
        if ($size -gt $Bytes.Length - $offset -or $step -le 16 -or
            $entries -lt $step -or $entries % $step -ne 0) {
            throw 'Invalid EFI signature list.'
        }
        $end = $offset + $size
        for ($i = $offset + 28 + $header; $i -lt $end; $i += $step) {
            "$type/$([Convert]::ToBase64String($Bytes, ($i + 16), ($step - 16)))"
        }
        $offset = $end
    }
}

function Get-CertificateEntry($Certificate) {
    # EFI_CERT_X509_GUID
    "a5c059a1-94e4-4aa7-87b5-ab155c2bf072/$([Convert]::ToBase64String($Certificate.RawData))"
}

function Find-SdkSignTool {
    # Use the SDK installation, including when running as administrator.
    $bin = [Environment]::GetFolderPath('ProgramFilesX86') + '\Windows Kits\10\bin'
    Get-ChildItem -Path "$bin\10.*\x64\signtool.exe" -File -ErrorAction SilentlyContinue |
        Sort-Object { [version]$_.Directory.Parent.Name } -Descending | Select-Object -First 1
}

function Get-SignToolDownload {
    # X64 SignTool from Microsoft.Windows.SDK.BuildTools 10.0.22621.2428.
    $url = 'https://msdl.microsoft.com/download/symbols/signtool.exe/78654E037a000/signtool.exe'
    $client = New-Object Net.WebClient
    $original = [Net.ServicePointManager]::SecurityProtocol
    try {
        [Net.ServicePointManager]::SecurityProtocol = 3072 # TLS 1.2
        return ,$client.DownloadData($url)
    } catch {
        throw "Could not download SignTool from $url. Install the Windows SDK Signing Tools for Desktop Apps for offline use. $_"
    } finally {
        $client.Dispose()
        [Net.ServicePointManager]::SecurityProtocol = $original
    }
}

function Invoke-SignTool {
    $tool = Find-SdkSignTool
    $work = $null
    try {
        if ($tool) {
            $exe = $tool.FullName
        } else {
            Write-Host 'Downloading x64 SignTool from Microsoft for the KEK signature.'
            $bytes = Get-SignToolDownload
            if ((Get-DataSha256 $bytes) -ne 'cd8015e0de5f7aff52ea1971f58c7853ad7b53380b5bed685b60de76947cd9fa') {
                throw 'Unexpected SignTool SHA256. Nothing was executed.'
            }
            # This command runs elevated. Use a fresh, admin-only location for the executable and DLL search.
            $path = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) ("UefiSeven-" + [guid]::NewGuid())
            $work = New-Item -ItemType Directory -Path $path -ErrorAction Stop
            $exe = Join-Path $work.FullName 'signtool.exe'
            [IO.File]::WriteAllBytes($exe, $bytes)
        }
        & $exe sign /fd SHA256 @args
        if ($LASTEXITCODE -ne 0) { throw "SignTool failed with exit code $LASTEXITCODE." }
    } finally {
        if ($work) { Remove-Item -LiteralPath $work.FullName -Recurse -Force }
    }
}
