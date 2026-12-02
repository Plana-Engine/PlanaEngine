<#
.SYNOPSIS
    Headless smoke test: loads every scene and steps a few frames, reporting the ones that fail.

.DESCRIPTION
    Committed scenes (content/scenes, games/*/content/scenes) are already covered by CTest
    ("Every system declares the components it touches in every shipped scene"). This script is
    for the gitignored local-only scenes under content/local/scenes, which CI never sees: run it
    after pulling format changes (and their migration scripts) to confirm every local scene still
    loads. -All also checks the committed engine scenes.

    It refuses to run an executable older than the sources, since an old build cannot load
    scenes written for newer code and would report false failures.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts/smoke_scenes.ps1
    powershell -ExecutionPolicy Bypass -File scripts/smoke_scenes.ps1 -All -Render -Preset windows-release
#>
param(
    [string]$Preset = "windows-debug",
    # Also load the committed engine scenes under content/scenes.
    [switch]$All,
    # Render each frame on the GPU too (slower; catches missing cooked assets and shader errors).
    [switch]$Render,
    [int]$Frames = 5
)

# Continue: under Stop, PowerShell 5.1 turns any engine stderr line into a terminating error.
$ErrorActionPreference = "Continue"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$ContentDir = Join-Path $RepoRoot "content"
$Exe = Join-Path $RepoRoot "build\$Preset\bin\plana.exe"

if (-not (Test-Path $Exe)) {
    Write-Host "[오류] $Exe 이(가) 없습니다. 먼저 빌드하세요: scripts/build.ps1 -Preset $Preset -SkipTests" -ForegroundColor Red
    exit 2
}

$SourceDirs = @("engine", "tools", "games", "cmake") | ForEach-Object { Join-Path $RepoRoot $_ } | Where-Object { Test-Path $_ }
$NewestSource = Get-ChildItem -File -Recurse -Path $SourceDirs -Include "*.cpp", "*.h", "*.hpp", "*.inl", "*.slang", "*.cmake", "CMakeLists.txt", "plana_project.json" |
    Where-Object { $_.FullName -notmatch '\\games\\[^\\]+\\content\\' } |
    Sort-Object LastWriteTime -Descending | Select-Object -First 1
if ($null -ne $NewestSource -and (Get-Item $Exe).LastWriteTime -lt $NewestSource.LastWriteTime) {
    Write-Host "[오류] $Preset 빌드가 소스보다 오래되었습니다 (가장 최근 변경: $($NewestSource.FullName))." -ForegroundColor Red
    Write-Host "       먼저 다시 빌드하세요: scripts/build.ps1 -Preset $Preset -SkipTests" -ForegroundColor Red
    exit 2
}

$SceneDirs = @(Join-Path $ContentDir "local\scenes")
if ($All) { $SceneDirs += Join-Path $ContentDir "scenes" }
$Scenes = @($SceneDirs | Where-Object { Test-Path $_ } |
    ForEach-Object { Get-ChildItem -File -Recurse -Path $_ -Filter "*.scene.json" } | Sort-Object FullName)
if ($Scenes.Count -eq 0) {
    Write-Host "검사할 씬이 없습니다 (content/local/scenes 비어 있음)." -ForegroundColor Yellow
    exit 0
}

$Failed = @()
$Warned = @()
foreach ($Scene in $Scenes) {
    $Logical = "engine://" + $Scene.FullName.Substring($ContentDir.Length + 1).Replace("\", "/")
    $ExeArgs = @("--headless", "--content-root", $ContentDir, "--scene", $Logical, "--frames", "$Frames")
    if ($Render) { $ExeArgs += @("--render", "--width", "320", "--height", "240") }
    $Output = & $Exe @ExeArgs 2>&1 | ForEach-Object { "$_" }
    $Warnings = @($Output | Where-Object { $_ -match '\[WARN\]' } | Select-Object -Unique)
    if ($LASTEXITCODE -eq 0 -and $Warnings.Count -eq 0) {
        Write-Host ("  OK    {0}" -f $Logical) -ForegroundColor Green
    } elseif ($LASTEXITCODE -eq 0) {
        # Loaded, but warned (e.g. a system touching a component it does not declare): worth a look.
        Write-Host ("  WARN  {0}" -f $Logical) -ForegroundColor Yellow
        $Warnings | ForEach-Object { Write-Host "        $_" -ForegroundColor DarkYellow }
        $Warned += $Logical
    } else {
        Write-Host ("  FAIL  {0} (exit {1})" -f $Logical, $LASTEXITCODE) -ForegroundColor Red
        $Output | Where-Object { $_ -match '\[(ERROR|FATAL|WARN)\]' } | ForEach-Object { Write-Host "        $_" -ForegroundColor DarkRed }
        $Failed += $Logical
    }
}

Write-Host ("{0}/{1}개 씬 로드 성공 (경고 {2}개)" -f ($Scenes.Count - $Failed.Count), $Scenes.Count, $Warned.Count)
if ($Failed.Count -gt 0) { exit 1 }
exit 0
