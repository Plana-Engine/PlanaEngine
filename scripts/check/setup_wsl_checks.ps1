<#
.SYNOPSIS
    Makes the WSL distros in which scripts/check/pre_pr_check.ps1 runs the Linux-only CI checks (Linux build and tests,
    changed-line coverage, mutation testing), once per PC:
        powershell -ExecutionPolicy Bypass -File scripts/check/setup_wsl_checks.ps1
.DESCRIPTION
    Installs one distro per CI job, on that job's Ubuntu release ($PlanaWslDistros in scripts/dev/build_helpers.ps1), then
    runs scripts/check/wsl_checks.sh setup in it: the job's packages, vcpkg and a Python venv. Running it again updates them.
    Each distro with its builds takes 20 to 30 GB; `wsl --unregister <name>` removes one with everything in it.
#>
param()

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "..\dev\build_helpers.ps1")

$WslScript = ConvertTo-WslPath (Join-Path $PSScriptRoot "wsl_checks.sh")
foreach ($Step in $PlanaWslDistros.Keys) {
    $Distro = $PlanaWslDistros[$Step]
    if (-not (Test-WslDistro $Distro.Name)) {
        wsl.exe --install $Distro.Release --name $Distro.Name --no-launch
        if ($LASTEXITCODE -ne 0) { throw "wsl --install $($Distro.Release) failed; enable WSL first (wsl --install)." }
    }
    wsl.exe -d $Distro.Name -u root -- bash $WslScript setup $Step
    if ($LASTEXITCODE -ne 0) { throw "setting up $($Distro.Name) failed (output above)." }
}
