<#
.SYNOPSIS
    Shows what a build of the Release workflow would hand out and signs it with the key of make_release_key.ps1.
    Prints the signature that publish_release.yml asks for. Run by the person who holds the key: the signature is the
    approval of a release, and no secret.
    Needs only the build's release-preview.zip, saved by a browser, and the key file on this PC or on a USB stick.
#>
param([string]$Preview, [string]$KeyFile)

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [Text.Encoding]::UTF8
. (Join-Path $PSScriptRoot "release_signature.ps1")

if (-not $Preview) {
    $downloads = (New-Object -ComObject Shell.Application).NameSpace("shell:Downloads").Self.Path
    $Preview = Get-ChildItem $downloads -Filter "release-preview*.zip" | Sort-Object LastWriteTime |
        Select-Object -Last 1 -ExpandProperty FullName
    if (-not $Preview) {
        throw "$downloads 에 release-preview.zip이 없습니다. GitHub의 Release 빌드 화면에서 먼저 받아 주세요."
    }
}
if (-not $KeyFile) {
    $folders = @([Environment]::GetFolderPath("MyDocuments")) + @(Get-PSDrive -PSProvider FileSystem | ForEach-Object Root)
    $KeyFile = $folders | ForEach-Object { "$($_.TrimEnd('\'))\PlanaEngineReleaseKey\plana_release_key.pfx" } |
        Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $KeyFile) {
        throw "키 파일이 없습니다. PlanaEngineReleaseKey 폴더를 문서 폴더나 USB 맨 위에 놓아 주세요."
    }
}

$folder = Join-Path ([IO.Path]::GetTempPath()) "plana_release_preview"
Expand-Archive $Preview $folder -Force
$manifestFile = Join-Path $folder "manifest.json"
$manifest = Get-Content $manifestFile -Raw -Encoding UTF8 | ConvertFrom-Json
Write-Host "받은 파일: $Preview"
Write-Host "키 파일: $KeyFile"
Write-Host ""
Write-Host "버전 $($manifest.version): $($manifest.title)" -ForegroundColor Cyan
$manifest.notes | ForEach-Object { Write-Host "  - $_" }
foreach ($pack in $manifest.packs) {
    Write-Host ("  {0}: 파일 {1}개, {2:N1} MB" -f $pack.name, $pack.files.Count, ($pack.archive.size / 1MB))
}
Write-Host "파일 전체 목록: $(Join-Path $folder 'contents.txt')"
Write-Host ""

$password = Read-Host "이 배포본에 서명하려면 키 비밀번호를 입력하세요 (그만두려면 Ctrl+C)" -AsSecureString
$certificate = New-Object Security.Cryptography.X509Certificates.X509Certificate2 ($KeyFile, $password)
$key = [Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPrivateKey($certificate)
$signature = Get-ReleaseSignature $manifestFile $key
$certificate.Dispose()
if (-not (Test-ReleaseSignature $manifestFile $signature)) {
    throw "이 키는 런처에 들어 있는 공개 키와 짝이 아닙니다."
}

Write-Host ""
Write-Host "서명 (남에게 보여도 됩니다. 이 한 줄이 있어야 배포본이 공개됩니다):"
Write-Output $signature
