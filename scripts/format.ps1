<#
.SYNOPSIS
    Formats (or checks) all tracked C++ sources with the repository .clang-format.
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts/format.ps1
    powershell -ExecutionPolicy Bypass -File scripts/format.ps1 -Check
.NOTES
    CI pins clang-format 22.1.3. Override the binary with -ClangFormat or $env:CLANG_FORMAT.
#>
param(
    [switch]$Check,
    [string]$ClangFormat = $env:CLANG_FORMAT
)

$ErrorActionPreference = 'Stop'
$RequiredMajor = 22
$RepoRoot = Split-Path -Parent $PSScriptRoot
Set-Location $RepoRoot

if (-not $ClangFormat) {
    $ClangFormat = 'clang-format'
    if (Get-Command "clang-format-$RequiredMajor" -ErrorAction SilentlyContinue) {
        $ClangFormat = "clang-format-$RequiredMajor"
    }
}
if (-not (Get-Command $ClangFormat -ErrorAction SilentlyContinue)) {
    Write-Error "$ClangFormat not found (install clang-format 22.1.3: the VS 'C++ Clang tools' component or 'pip install clang-format==22.1.3')"
    exit 2
}
$VersionText = & $ClangFormat --version
if ($VersionText -match 'version (\d+)' -and [int]$Matches[1] -ne $RequiredMajor) {
    Write-Warning "$ClangFormat is version $($Matches[1]), CI uses $RequiredMajor; output may differ"
}

$Files = @(git ls-files -- '*.h' '*.hpp' '*.inl' '*.cpp' '*.cc')
if ($Files.Count -eq 0) { exit 0 }

if ($Check) {
    & $ClangFormat --dry-run --Werror @Files
    if ($LASTEXITCODE -ne 0) {
        Write-Error "Files above are not clang-formatted. Run scripts/format.ps1."
        exit 1
    }
    Write-Host "clang-format: $($Files.Count) files OK"
} else {
    & $ClangFormat -i @Files
    exit $LASTEXITCODE
}
