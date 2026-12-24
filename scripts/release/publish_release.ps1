<#
.SYNOPSIS
    Signs the newest build of the Release workflow with the key of make_release_key.ps1 and has GitHub publish it.
    Run by the person who holds the key, on their own PC: this signature is the approval of a release.
    Needs a signed-in GitHub CLI (gh).
#>
param([string]$KeyFile = (Join-Path ([Environment]::GetFolderPath("MyDocuments")) "PlanaEngineReleaseKey\plana_release_key.pfx"))

$ErrorActionPreference = "Stop"
[Console]::OutputEncoding = [Text.Encoding]::UTF8
. (Join-Path $PSScriptRoot "release_signature.ps1")
$Repository = "Plana-Engine/PlanaEngine"

if (-not (Test-Path $KeyFile)) {
    throw "$KeyFile 이 없습니다. 복사해 둔 키 파일을 이 자리에 놓아 주세요."
}
if (-not (Get-Command gh -ErrorAction SilentlyContinue)) {
    throw "GitHub CLI가 없습니다. winget install GitHub.cli 로 설치하고, 새 창에서 gh auth login 을 한 번 실행해 주세요."
}
$run = gh run list --repo $Repository --workflow release.yml --branch main --status success --limit 1 `
    --json databaseId | ConvertFrom-Json | Select-Object -First 1
if ($LASTEXITCODE -or -not $run) {
    throw "성공한 Release 빌드를 찾지 못했습니다. GitHub Actions에서 Release를 먼저 실행해 주세요."
}
$folder = Join-Path ([IO.Path]::GetTempPath()) "plana_release_$($run.databaseId)"
if (Test-Path $folder) {
    Remove-Item -Recurse $folder
}
gh run download $run.databaseId --repo $Repository --name release-preview --dir $folder
if ($LASTEXITCODE) {
    throw "빌드 결과를 받지 못했습니다."
}

$manifestFile = Join-Path $folder "manifest.json"
$manifest = Get-Content $manifestFile -Raw -Encoding UTF8 | ConvertFrom-Json
Write-Host ""
Write-Host "버전 $($manifest.version): $($manifest.title)" -ForegroundColor Cyan
$manifest.notes | ForEach-Object { Write-Host "  - $_" }
foreach ($pack in $manifest.packs) {
    Write-Host ("  {0}: 파일 {1}개, {2:N1} MB" -f $pack.name, $pack.files.Count, ($pack.archive.size / 1MB))
}
Write-Host "파일 전체 목록: $(Join-Path $folder 'contents.txt')"
Write-Host ""

$password = Read-Host "공개하려면 키 비밀번호를 입력하세요 (그만두려면 Ctrl+C)" -AsSecureString
$certificate = New-Object Security.Cryptography.X509Certificates.X509Certificate2 ($KeyFile, $password)
$key = [Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPrivateKey($certificate)
$signature = Get-ReleaseSignature $manifestFile $key
$certificate.Dispose()
if (-not (Test-ReleaseSignature $manifestFile $signature)) {
    throw "이 키는 런처에 들어 있는 공개 키와 짝이 아닙니다. 공개하지 않았습니다."
}

gh workflow run publish_release.yml --repo $Repository --ref main -f "build_run=$($run.databaseId)" -f "signature=$signature"
if ($LASTEXITCODE) {
    throw "공개 작업을 시작하지 못했습니다."
}
Write-Host "공개 작업을 시작했습니다. 몇 분 뒤 https://github.com/$Repository/releases/latest 에 나타납니다." -ForegroundColor Green
