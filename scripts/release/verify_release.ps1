<#
.SYNOPSIS
    Fails unless a folder holds exactly the files a signed release says. .github/workflows/release.yml runs it
    before anything becomes public.
#>
param(
    [Parameter(Mandatory)][string]$Folder,
    [Parameter(Mandatory)][string]$Signature
)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "release_signature.ps1")

$manifestFile = Join-Path $Folder "manifest.json"
if (-not (Test-ReleaseSignature $manifestFile $Signature)) {
    throw "manifest.json is not signed with the release key"
}
$manifest = Get-Content $manifestFile -Raw -Encoding UTF8 | ConvertFrom-Json
$assets = @($manifest.launcher, $manifest.installer) + @($manifest.packs | ForEach-Object { $_.archive })
$new = @($assets | Where-Object { $_.release_tag -eq "v$($manifest.version)" })
foreach ($asset in $new) {
    $hash = (Get-FileHash (Join-Path $Folder $asset.file_name) -Algorithm SHA256).Hash
    if ($hash -ne $asset.sha256) {
        throw "$($asset.file_name) is not the file that was signed"
    }
}
$expected = @("manifest.json", "contents.txt") + @($new | ForEach-Object { $_.file_name })
$extra = @(Get-ChildItem $Folder | Where-Object { $_.Name -notin $expected })
if ($extra) {
    throw "the release does not name $($extra.Name -join ', ')"
}
