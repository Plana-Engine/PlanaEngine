# The signature of a release's manifest.json, which the launcher checks before it reads the manifest
# (tools/launcher/src/ReleaseSignature.cpp). Dot-source this file; it works in Windows PowerShell 5.1 and in PowerShell 7.

# Base64 of a BCRYPT_ECCPUBLIC_BLOB. The launcher is built with it.
$ReleasePublicKeyFile = Join-Path $PSScriptRoot "..\..\tools\launcher\release_public_key.txt"

function Get-ReleaseSignature([string]$Path, [System.Security.Cryptography.ECDsa]$Key) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    return [Convert]::ToBase64String($Key.SignData($bytes, [Security.Cryptography.HashAlgorithmName]::SHA256))
}

function Test-ReleaseSignature([string]$Path, [string]$Signature) {
    if (-not (Test-Path $ReleasePublicKeyFile)) {
        throw "$ReleasePublicKeyFile is missing: make the key first (scripts/release/make_release_key.ps1)"
    }
    $blob = [Convert]::FromBase64String((Get-Content $ReleasePublicKeyFile -TotalCount 1).Trim())
    $format = [Security.Cryptography.CngKeyBlobFormat]::EccPublicBlob
    $key = New-Object Security.Cryptography.ECDsaCng ([Security.Cryptography.CngKey]::Import($blob, $format))
    try {
        $signatureBytes = [Convert]::FromBase64String($Signature.Trim())
    } catch [FormatException] {
        return $false
    }
    $bytes = [IO.File]::ReadAllBytes($Path)
    return $key.VerifyData($bytes, $signatureBytes, [Security.Cryptography.HashAlgorithmName]::SHA256)
}
