<#
.SYNOPSIS
    Formats every tracked file, or only checks them with -Check: scripts/check/format_code.py.
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts/check/format.ps1
    powershell -ExecutionPolicy Bypass -File scripts/check/format.ps1 -Check
#>
param(
    [switch]$Check,
    [string]$ClangFormat = $env:CLANG_FORMAT,
    [string]$Ruff = $env:RUFF
)

$env:CLANG_FORMAT = $ClangFormat
$env:RUFF = $Ruff
$Python = if (Get-Command python -ErrorAction SilentlyContinue) { 'python' } else { 'python3' }
[string[]]$Options = if ($Check) { '--check' } else { @() }
& $Python -B (Join-Path $PSScriptRoot 'format_code.py') @Options
exit $LASTEXITCODE
