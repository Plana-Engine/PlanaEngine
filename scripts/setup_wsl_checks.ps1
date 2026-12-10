<#
.SYNOPSIS
    Makes the WSL distro in which scripts/pre_pr_check.ps1 runs the Linux-only CI checks (changed-line coverage and
    mutation testing), once per PC:
        powershell -ExecutionPolicy Bypass -File scripts/setup_wsl_checks.ps1
.DESCRIPTION
    Installs Ubuntu 24.04 (the CI runners' release) as the WSL distro "plana-checks", then runs
    scripts/wsl_checks.sh setup in it: the CI jobs' packages (Lavapipe, Clang 19, Mull), vcpkg and a Python venv.
    Running it again updates them. The distro and its builds take about 30 GB;
    `wsl --unregister plana-checks` removes all of it.
#>
param()

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "build_helpers.ps1")

if (-not (Test-PlanaWslDistro)) {
    wsl.exe --install Ubuntu-24.04 --name $PlanaWslDistro --no-launch
    if ($LASTEXITCODE -ne 0) { throw "wsl --install failed; WSL needs to be enabled first (wsl --install)." }
}
wsl.exe -d $PlanaWslDistro -u root -- bash (ConvertTo-WslPath (Join-Path $PSScriptRoot "wsl_checks.sh")) setup
exit $LASTEXITCODE
