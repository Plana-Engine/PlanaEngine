<#
.SYNOPSIS
    Rebuild and restart for the Editor AI chat (Windows). The engine starts this script, quits, and the script
    waits for it to exit, rebuilds the executables, and starts the engine again where the game was (Fast Restart), where the chat
    reads the build result and continues the conversation.
    The plan JSON is written by plana::agent::WriteAiChatRestartPlan (engine/agent/src/AiChatRestart.cpp).
#>
param(
    [Parameter(Mandatory = $true)][string]$PlanPath
)

$ErrorActionPreference = "Continue"
try { $Host.UI.RawUI.WindowTitle = "PlanaEngine rebuild and restart" } catch {}

$Plan = Get-Content -Raw -Encoding UTF8 -LiteralPath $PlanPath | ConvertFrom-Json

$WaitLines = @()
$EngineStopped = $false
if ($Plan.WaitProcessId -gt 0) {
    $Engine = Get-Process -Id $Plan.WaitProcessId -ErrorAction SilentlyContinue
    if ($Engine) {
        $WaitStart = Get-Date
        if ($Engine.WaitForExit(60000)) {
            $WaitLines += "Engine (process $($Plan.WaitProcessId)) exited after $([int]((Get-Date) - $WaitStart).TotalSeconds) s."
        } else {
            Stop-Process -Id $Plan.WaitProcessId -Force -ErrorAction SilentlyContinue
            [void]$Engine.WaitForExit(10000)
            $EngineStopped = $true
            $WaitLines += "Engine (process $($Plan.WaitProcessId)) had not exited after 60 s; stopped it."
        }
        $Engine.Dispose()
    }
    Start-Sleep -Milliseconds 500
}

. (Join-Path $PSScriptRoot "build_helpers.ps1")
try { Enter-VsDevShellIfNeeded } catch { Write-Host "$_ Building with the current environment." }

Set-Content -LiteralPath $Plan.LogPath -Value $WaitLines -Encoding UTF8
$BuildStart = Get-Date
$ExitCode = Invoke-LoggedBuild -BuildDirectory $Plan.BuildDirectory -Targets $Plan.Targets -LogPath $Plan.LogPath
$BuildSec = [Math]::Round(((Get-Date) - $BuildStart).TotalSeconds, 1).ToString([Globalization.CultureInfo]::InvariantCulture)

$StoppedJson = if ($EngineStopped) { "true" } else { "false" }
$LaunchedUnixMs = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
Set-Content -LiteralPath $Plan.ResultPath -Value "{`"BuildExitCode`": $ExitCode, `"EngineStopped`": $StoppedJson, `"BuildSec`": $BuildSec, `"LaunchedUnixMs`": $LaunchedUnixMs}" -Encoding ASCII
if (Test-Path -LiteralPath $Plan.Executable) {
    $Start = @{ FilePath = $Plan.Executable; WorkingDirectory = $Plan.WorkingDirectory }
    if ($Plan.ArgumentLine) { $Start.ArgumentList = $Plan.ArgumentLine }
    Start-Process @Start
} else {
    Write-Host "Executable '$($Plan.Executable)' is missing after the build; start the engine by hand."
    Read-Host "Press Enter to close"
}
