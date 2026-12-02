<#
.SYNOPSIS
    Formats (or checks) all tracked C++ sources with the repository .clang-format, then the repository
    JSON data files (content/, samples/, games/) with scripts/format_json.py (canonical layout).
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

$Python = if (Get-Command python -ErrorAction SilentlyContinue) { 'python' } else { 'python3' }
$JsonArgs = @('scripts/format_json.py')
if ($Check) { $JsonArgs += '--check' }
& $Python @JsonArgs
$JsonStatus = $LASTEXITCODE

$Files = @(git ls-files -- '*.h' '*.hpp' '*.inl' '*.cpp' '*.cc')
if ($Files.Count -eq 0) { exit $JsonStatus }

if ($Check) {
    & $ClangFormat --dry-run --Werror @Files
    if ($LASTEXITCODE -ne 0) {
        Write-Error "Files above are not clang-formatted. Run scripts/format.ps1."
        exit 1
    }
    Write-Host "clang-format: $($Files.Count) files OK"
    exit $JsonStatus
} else {
    & $ClangFormat -i @Files
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    exit $JsonStatus
}
