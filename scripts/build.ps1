<#
.SYNOPSIS
    Single-command Configure -> Build -> Test runner for PlanaEngine on Windows.
    Automatically enters the Visual Studio x64 Developer Shell if cl.exe/cmake.exe are not in PATH.
#>
param(
    [ValidateSet("windows-debug", "windows-release", "headless-debug", "headless-release")]
    [string]$Preset = "windows-debug",

    [switch]$SkipTests
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot

if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue) -or -not (Get-Command cmake.exe -ErrorAction SilentlyContinue)) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) {
        throw "vswhere.exe not found and cl.exe/cmake.exe are not in PATH."
    }
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vsPath) {
        throw "Visual Studio with C++ x64 tools not found."
    }
    $devShell = Join-Path $vsPath "Common7\Tools\Launch-VsDevShell.ps1"
    & $devShell -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
}

Push-Location $RepoRoot
try {
    if ($SkipTests) {
        cmake --preset $Preset
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        cmake --build --preset $Preset
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    } else {
        cmake --workflow --preset $Preset
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
} finally {
    Pop-Location
}
