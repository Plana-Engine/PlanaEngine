<#
.SYNOPSIS
    Makes the key that signs releases, once. Every launcher accepts only releases signed with it.
    Writes one password-protected file and prints the public half, which goes into tools/launcher/release_public_key.txt.
    Only the owner of the key passes the file and its password on, and only to the environment `release` of this
    repository, where scripts/release/sign_release.ps1 uses them: never into the repository or a chat.
#>
param([string]$KeyFile = (Join-Path ([Environment]::GetFolderPath("MyDocuments")) "PlanaEngineReleaseKey\plana_release_key.pfx"))

$ErrorActionPreference = "Stop"

if (Test-Path $KeyFile) {
    throw "$KeyFile 이 이미 있습니다. 새 키를 만들면 이미 나눠 준 런처가 업데이트를 받지 못합니다."
}
do {
    $password = Read-Host "새 비밀번호 (12자 이상)" -AsSecureString
    $again = Read-Host "한 번 더" -AsSecureString
    $text = [Net.NetworkCredential]::new("", $password).Password
    $isGood = $text.Length -ge 12 -and $text -ceq [Net.NetworkCredential]::new("", $again).Password
    if (-not $isGood) {
        Write-Host "12자보다 짧거나 서로 다릅니다. 다시 입력해 주세요." -ForegroundColor Yellow
    }
} until ($isGood)

# The certificate is only the wrapper of the key file; the Windows key store does not keep the key.
$certificate = New-SelfSignedCertificate -Subject "CN=Plana Engine releases" -Type Custom -KeyUsage DigitalSignature `
    -KeyAlgorithm ECDSA_nistP256 -KeyExportPolicy Exportable -CertStoreLocation Cert:\CurrentUser\My
try {
    New-Item -ItemType Directory -Force (Split-Path $KeyFile) | Out-Null
    Export-PfxCertificate -Cert $certificate -FilePath $KeyFile -Password $password `
        -CryptoAlgorithmOption AES256_SHA256 | Out-Null
    $key = [Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPublicKey($certificate)
    $publicKey = [Convert]::ToBase64String($key.Key.Export([Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob))
} finally {
    Remove-Item "Cert:\CurrentUser\My\$($certificate.Thumbprint)" -DeleteKey
}

Write-Host ""
Write-Host "키 파일: $KeyFile"
Write-Host "이 파일을 USB 등 다른 곳에도 복사해 두고, 비밀번호를 잊지 마세요." -ForegroundColor Yellow
Write-Host "둘 중 하나라도 잃으면 이미 설치된 런처에 업데이트를 보낼 수 없습니다." -ForegroundColor Yellow
Write-Host ""
Write-Host "공개 키 (남에게 보여도 됩니다. 이 한 줄만 Claude에게 전해 주세요):"
Write-Output $publicKey
