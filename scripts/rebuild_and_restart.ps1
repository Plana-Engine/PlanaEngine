<#
.SYNOPSIS
    Rebuild and restart for the DevTools AI chat (Windows). The engine starts this script, quits, and the script
    waits for it to exit, rebuilds the executables, and starts the engine again where the game was (Fast Restart), where the chat
    reads the build result and continues the conversation.
    The plan JSON is written by plana::agent::WriteAiChatRestartPlan (engine/agent/src/AiChatRestart.cpp).
#>
param(
    [Parameter(Mandatory = $true)][string]$PlanPath
)

$ErrorActionPreference = "Continue"
try { $Host.UI.RawUI.WindowTitle = "PlanaEngine rebuild and restart" } catch {}

$Plan = Get-Content -Raw -LiteralPath $PlanPath | ConvertFrom-Json

# 1. Wait for the engine (and the AI chat processes it owned) to exit, so its executables can be relinked. One that has
# not exited after a minute is stopped: it already quit, and while it runs its executable cannot be relinked
# (LNK1168) and a second engine would start beside it. The times go to the top of the log.
$WaitLines = @()
$EngineStopped = $false
if ($Plan.wait_process_id -gt 0) {
    $Engine = Get-Process -Id $Plan.wait_process_id -ErrorAction SilentlyContinue
    if ($Engine) {
        $WaitStart = Get-Date
        if ($Engine.WaitForExit(60000)) {
            $WaitLines += "Engine (process $($Plan.wait_process_id)) exited after $([int]((Get-Date) - $WaitStart).TotalSeconds) s."
        } else {
            Stop-Process -Id $Plan.wait_process_id -Force -ErrorAction SilentlyContinue
            [void]$Engine.WaitForExit(10000)
            $EngineStopped = $true
            $WaitLines += "Engine (process $($Plan.wait_process_id)) had not exited after 60 s; stopped it."
        }
        $Engine.Dispose()
    }
    Start-Sleep -Milliseconds 500
}

# 2. Build inside the Visual Studio developer environment (scripts/build_helpers.ps1, shared with build.ps1).
. (Join-Path $PSScriptRoot "build_helpers.ps1")
try { Enter-VsDevShellIfNeeded } catch { Write-Host "$_ Building with the current environment." }

$BuildArguments = @("--build", $Plan.build_directory)
if ($Plan.targets.Count -gt 0) {
    $BuildArguments += "--target"
    $BuildArguments += $Plan.targets
}
Write-Host "Rebuilding: cmake $($BuildArguments -join ' ')"
# UTF-8 log (Tee-Object would write UTF-16 on Windows PowerShell 5.1); the restarted engine shows its tail to the AI.
Set-Content -LiteralPath $Plan.log_path -Value $WaitLines -Encoding UTF8
$BuildStart = Get-Date
& cmake @BuildArguments 2>&1 | ForEach-Object {
    $Line = "$_"
    Add-Content -LiteralPath $Plan.log_path -Value $Line -Encoding UTF8
    Write-Host $Line
}
$ExitCode = $LASTEXITCODE
if ($null -eq $ExitCode) { $ExitCode = 1 }
$BuildSec = [Math]::Round(((Get-Date) - $BuildStart).TotalSeconds, 1).ToString([Globalization.CultureInfo]::InvariantCulture)

# 3. Leave the result for the restarted engine (with the build time and when it starts, for the times the chat shows),
# then start it (the previous executable after a failed build).
$StoppedJson = if ($EngineStopped) { "true" } else { "false" }
$LaunchedUnixMs = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
Set-Content -LiteralPath $Plan.result_path -Value "{`"build_exit_code`": $ExitCode, `"engine_stopped`": $StoppedJson, `"build_sec`": $BuildSec, `"launched_unix_ms`": $LaunchedUnixMs}" -Encoding ASCII
if (Test-Path -LiteralPath $Plan.executable) {
    $Start = @{ FilePath = $Plan.executable; WorkingDirectory = $Plan.working_directory }
    if ($Plan.argument_line) { $Start.ArgumentList = $Plan.argument_line }
    Start-Process @Start
} else {
    Write-Host "Executable '$($Plan.executable)' is missing after the build; start the engine by hand."
    Read-Host "Press Enter to close"
}
