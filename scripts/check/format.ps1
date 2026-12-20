<#
.SYNOPSIS
    Formats (or checks) all tracked C++ sources with the repository .clang-format, the repository JSON data
    files (content/, games/) with scripts/check/format_json.py (canonical layout), Markdown with scripts/check/format_markdown.py
    (one sentence per line), and Python with ruff (pyproject.toml) and scripts/check/check_python_names.py (banned abbreviations, reported, never rewritten).
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts/check/format.ps1
    powershell -ExecutionPolicy Bypass -File scripts/check/format.ps1 -Check
.NOTES
    CI pins clang-format 22.1.3 and ruff 0.16.9. Override the binaries with -ClangFormat / $env:CLANG_FORMAT and
    -Ruff / $env:RUFF.
#>
param(
    [switch]$Check,
    [string]$ClangFormat = $env:CLANG_FORMAT,
    [string]$Ruff = $env:RUFF
)

$ErrorActionPreference = 'Stop'
$RequiredMajor = 22
$RepoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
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
$JsonArgs = @('scripts/check/format_json.py')
if ($Check) { $JsonArgs += '--check' }
& $Python @JsonArgs
$JsonStatus = $LASTEXITCODE

$MarkdownArgs = @('-B', 'scripts/check/format_markdown.py')
if ($Check) { $MarkdownArgs += '--check' }
& $Python @MarkdownArgs
if ($JsonStatus -eq 0) { $JsonStatus = $LASTEXITCODE }

$PythonFiles = @(git ls-files -- '*.py')
if ($PythonFiles.Count -gt 0) {
    if (-not $Ruff) { $Ruff = 'ruff' }
    if (-not (Get-Command $Ruff -ErrorAction SilentlyContinue)) {
        Write-Error "$Ruff not found (pip install ruff==0.16.9)"
        exit 2
    }
    $PythonStatus = 0
    if ($Check) {
        & $Ruff format --no-cache --check @PythonFiles
        if ($LASTEXITCODE -ne 0) { $PythonStatus = 1 }
        & $Ruff check --no-cache @PythonFiles
        if ($LASTEXITCODE -ne 0) { $PythonStatus = 1 }
        if ($PythonStatus -ne 0) {
            Write-Host "error: Python is not ruff-clean. Run scripts/check/format.ps1; fix what ruff check still reports by hand."
        }
    } else {
        & $Ruff format --no-cache @PythonFiles
        & $Ruff check --no-cache --fix @PythonFiles
        if ($LASTEXITCODE -ne 0) { $PythonStatus = $LASTEXITCODE }
    }
    & $Python -B scripts/check/check_python_names.py -- @PythonFiles
    if ($LASTEXITCODE -ne 0) { $PythonStatus = 1 }
    if ($JsonStatus -eq 0) { $JsonStatus = $PythonStatus }
}

$Files = @(git ls-files -- '*.h' '*.hpp' '*.inl' '*.cpp' '*.cc')
if ($Files.Count -eq 0) { exit $JsonStatus }

if ($Check) {
    & $ClangFormat --dry-run --Werror @Files
    if ($LASTEXITCODE -ne 0) {
        Write-Error "Files above are not clang-formatted. Run scripts/check/format.ps1."
        exit 1
    }
    Write-Host "clang-format: $($Files.Count) files OK"
    exit $JsonStatus
} else {
    & $ClangFormat -i @Files
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    exit $JsonStatus
}
