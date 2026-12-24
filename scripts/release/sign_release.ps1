<#
.SYNOPSIS
    Prints the signature of a release's manifest.json. .github/workflows/release.yml runs it in the one job that sees the
    key of make_release_key.ps1: PLANA_RELEASE_KEY is the key file as base64, PLANA_RELEASE_KEY_PASSWORD its password.
#>
param([Parameter(Mandatory)][string]$ManifestFile)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "release_signature.ps1")

if (-not $env:PLANA_RELEASE_KEY -or -not $env:PLANA_RELEASE_KEY_PASSWORD) {
    throw "the environment 'release' of this repository has no PLANA_RELEASE_KEY and PLANA_RELEASE_KEY_PASSWORD"
}
$certificate = [Security.Cryptography.X509Certificates.X509Certificate2]::new(
    [Convert]::FromBase64String($env:PLANA_RELEASE_KEY),
    $env:PLANA_RELEASE_KEY_PASSWORD
)
$key = [Security.Cryptography.X509Certificates.ECDsaCertificateExtensions]::GetECDsaPrivateKey($certificate)
$signature = Get-ReleaseSignature $ManifestFile $key
$certificate.Dispose()
if (-not (Test-ReleaseSignature $ManifestFile $signature)) {
    throw "the key does not belong to tools/launcher/release_public_key.txt"
}
Write-Output $signature
