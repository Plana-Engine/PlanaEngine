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

# On an interactive console, Ninja's "[N/M] <step>" lines collapse into one updating line
# ("빌드 중  42% (123/290) foo.cpp.obj"). Every other line (warnings, errors, test output) is
# printed in full. Redirected output (CI, agents, logs) passes through unchanged.
$Script:ShowProgress = -not [Console]::IsOutputRedirected
$Script:ProgressShown = $false

function Get-DisplayWidth([string]$Text) {
    $Width = 0
    foreach ($Ch in $Text.ToCharArray()) { $Width += $(if ([int]$Ch -ge 0x1100) { 2 } else { 1 }) }
    return $Width
}

# Ends the progress line with a newline so the last percentage stays visible.
function Complete-ProgressLine {
    if ($Script:ProgressShown) { [Console]::WriteLine() }
    $Script:ProgressShown = $false
}

function Clear-ProgressLine {
    if (-not $Script:ProgressShown) { return }
    $Cols = 80
    try { $Cols = [Console]::WindowWidth } catch {}
    [Console]::Write("`r" + (" " * [Math]::Max(0, $Cols - 1)) + "`r")
    $Script:ProgressShown = $false
}

function Write-BuildLine {
    param([Parameter(ValueFromPipeline = $true)][string]$Line)
    process {
        if ($Script:ShowProgress -and $Line -match '^\[(\d+)/(\d+)\]\s*(.*)$') {
            $Done = [int]$Matches[1]
            $Total = [int]$Matches[2]
            $Percent = if ($Total -gt 0) { [int][Math]::Floor(100.0 * $Done / $Total) } else { 0 }
            $Step = $Matches[3].Trim()
            if ($Step -match '\s(\S+)$') { $Step = $Matches[1] }
            $Step = $Step.Substring($Step.LastIndexOfAny([char[]]'/\') + 1)
            $Text = "빌드 중 {0,3}% ({1}/{2}) {3}" -f $Percent, $Done, $Total, $Step
            $Cols = 80
            try { $Cols = [Console]::WindowWidth } catch {}
            $MaxWidth = [Math]::Max(10, $Cols - 1)
            while ((Get-DisplayWidth $Text) -gt $MaxWidth) { $Text = $Text.Substring(0, $Text.Length - 1) }
            [Console]::Write("`r" + $Text + (" " * ($MaxWidth - (Get-DisplayWidth $Text))))
            $Script:ProgressShown = $true
            return
        }
        Clear-ProgressLine
        Write-Host $Line
    }
}

Push-Location $RepoRoot
try {
    if ($SkipTests) {
        cmake --preset $Preset
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        cmake --build --preset $Preset | Write-BuildLine
        $Code = $LASTEXITCODE
        Complete-ProgressLine
        if ($Code -ne 0) { exit $Code }
    } else {
        cmake --workflow --preset $Preset | Write-BuildLine
        $Code = $LASTEXITCODE
        Complete-ProgressLine
        if ($Code -ne 0) { exit $Code }
    }
    # CI never sees the gitignored local scenes, so check them against the new executable here. A scene that does not
    # load is reported (and shown in the launcher menu) but does not fail the build.
    if (Test-Path (Join-Path $RepoRoot "content\local\scenes")) {
        Write-Host "로컬 씬 점검 중..."
        powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "smoke_scenes.ps1") -Preset $Preset -AfterBuild
        $global:LASTEXITCODE = 0
    }
} finally {
    Pop-Location
}
