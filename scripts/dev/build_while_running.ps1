<#
.SYNOPSIS
    The build of the Editor AI chat's engine_rebuild_restart while the engine goes on running (Windows; started by
    plana::agent::AiChatRebuild, which reads the exit code and the log).
#>
param(
    [Parameter(Mandatory = $true)][string]$BuildDirectory,
    [Parameter(Mandatory = $true)][string]$LogPath,
    [Parameter(ValueFromRemainingArguments = $true)][string[]]$Targets
)

$ErrorActionPreference = "Continue"
. (Join-Path $PSScriptRoot "build_helpers.ps1")
try { Enter-VsDevShellIfNeeded } catch { Write-Host "$_ Building with the current environment." }
# Closing the Editor ends this build and every process it started; with its own PDB server, builds elsewhere go on.
$env:_MSPDBSRV_ENDPOINT_ = "plana_$PID"
Set-Content -LiteralPath $LogPath -Value @() -Encoding UTF8
exit (Invoke-LoggedBuild -BuildDirectory $BuildDirectory -Targets $Targets -LogPath $LogPath)
