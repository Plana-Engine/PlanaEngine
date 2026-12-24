<#
.SYNOPSIS
    Single-command Configure -> Build -> Test runner for PlanaEngine on Windows.
    Automatically enters the Visual Studio x64 Developer Shell if cl.exe/cmake.exe are not in PATH.
.PARAMETER Targets
    Builds only these CMake targets (comma-separated) and runs no tests. The launcher names what it is about to start, so
    opening the Editor does not wait for the test programs.
#>
param(
    [ValidateSet("windows-debug", "windows-release", "windows-profile", "headless-debug", "headless-release")]
    [string]$Preset = "windows-debug",

    [switch]$SkipTests,

    [string]$Targets = ""
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

. (Join-Path $PSScriptRoot "build_helpers.ps1")
Enter-VsDevShellIfNeeded

$Script:ShowProgress = -not [Console]::IsOutputRedirected
$Script:ProgressShown = $false

function Get-DisplayWidth([string]$Text) {
    $Width = 0
    foreach ($Ch in $Text.ToCharArray()) { $Width += $(if ([int]$Ch -ge 0x1100) { 2 } else { 1 }) }
    return $Width
}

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
    $StaleCompiler = Remove-StaleCompilerCache -BuildDirectory (Join-Path $RepoRoot "build\$Preset")
    if ($StaleCompiler) {
        Write-Host "컴파일러가 바뀌어 CMake 캐시를 지우고 다시 구성합니다 (없는 컴파일러: $StaleCompiler)."
    }
    # PC builds leave clang-tidy to scripts/check/pre_pr_check.ps1 (its tidy step) and precompile World.h for game code, so
    # an edit rebuilds in seconds; CI builds with neither (CMakeLists.txt).
    $CompilerCache = if (Get-Command ccache.exe -ErrorAction SilentlyContinue) { "ON" } else { "OFF" }
    if ($CompilerCache -eq "OFF") {
        Write-Host "ccache가 없어 다른 worktree가 컴파일한 결과를 쓰지 못합니다. 설치: winget install Ccache.Ccache" -ForegroundColor Yellow
    }
    $CacheEntries = @("PLANA_PRECOMPILED_HEADERS=ON", "PLANA_COMPILER_CACHE=$CompilerCache")
    if (Test-ConfigureNeeded -BuildDirectory (Join-Path $RepoRoot "build\$Preset") -CacheEntries $CacheEntries `
            -PresetsFile (Join-Path $RepoRoot "CMakePresets.json")) {
        cmake --preset $Preset ($CacheEntries | ForEach-Object { "-D$_" })
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    if ($SkipTests -or $Targets) {
        $TargetArguments = @(if ($Targets) { "--target"; $Targets.Split(",") })
        cmake --build --preset $Preset @TargetArguments | Write-BuildLine
        $Code = $LASTEXITCODE
        Complete-ProgressLine
        if ($Code -ne 0) { exit $Code }
    } else {
        cmake --workflow --preset $Preset | Write-BuildLine
        $Code = $LASTEXITCODE
        Complete-ProgressLine
        if ($Code -ne 0) { exit $Code }
    }
    if (Test-Path (Join-Path $RepoRoot "content\local\scenes")) {
        Write-Host "로컬 씬 점검 중..."
        powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "smoke_scenes.ps1") -Preset $Preset -AfterBuild
        $global:LASTEXITCODE = 0
    }
} finally {
    Pop-Location
}
