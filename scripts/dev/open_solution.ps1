<#
.SYNOPSIS
    Creates or updates the Visual Studio solution (build/visual-studio/PlanaEngine.slnx) and opens it; open_solution.bat runs it.
    Its build folder is its own, so run_plana.bat (build/windows-debug) is not affected.
#>
$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
. (Join-Path $PSScriptRoot "build_helpers.ps1")
Enter-VsDevShellIfNeeded

Push-Location $RepoRoot
try {
    Write-Host "Visual Studio 솔루션을 최신 코드로 맞추는 중입니다. 처음에는 몇 분 걸릴 수 있습니다..."
    cmake --preset visual-studio
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Invoke-Item "build\visual-studio\PlanaEngine.slnx"
} finally {
    Pop-Location
}
