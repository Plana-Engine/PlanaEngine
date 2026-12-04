<#
.SYNOPSIS
    Rebuild and restart for the DevTools AI chat (Windows). The engine starts this script, quits, and the script
    waits for it to exit, rebuilds the executables, and starts the engine again in the same scene, where the chat
    reads the build result and continues the conversation.
    The plan JSON is written by plana::agent::WriteAiChatRestartPlan (engine/agent/src/AiChatRestart.cpp).
#>
param(
    [Parameter(Mandatory = $true)][string]$PlanPath
)

$ErrorActionPreference = "Continue"
try { $Host.UI.RawUI.WindowTitle = "PlanaEngine rebuild and restart" } catch {}

$Plan = Get-Content -Raw -LiteralPath $PlanPath | ConvertFrom-Json

# 1. Wait for the engine (and the AI chat processes it owned) to exit, so its executables can be relinked.
if ($Plan.wait_process_id -gt 0) {
    $Engine = Get-Process -Id $Plan.wait_process_id -ErrorAction SilentlyContinue
    if ($Engine) {
        if (-not $Engine.WaitForExit(60000)) {
            Write-Host "Engine did not exit within 60 s; building anyway."
        }
    }
    Start-Sleep -Milliseconds 500
}

# 2. Build inside the Visual Studio developer environment (same rule as scripts/build.ps1).
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $VsWhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $VsWhere) {
        $VsPath = & $VsWhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($VsPath) {
            & (Join-Path $VsPath "Common7\Tools\Launch-VsDevShell.ps1") -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
        }
    }
}

$BuildArguments = @("--build", $Plan.build_directory)
if ($Plan.targets.Count -gt 0) {
    $BuildArguments += "--target"
    $BuildArguments += $Plan.targets
}
Write-Host "Rebuilding: cmake $($BuildArguments -join ' ')"
# UTF-8 log (Tee-Object would write UTF-16 on Windows PowerShell 5.1); the restarted engine shows its tail to the AI.
Set-Content -LiteralPath $Plan.log_path -Value "" -Encoding UTF8
& cmake @BuildArguments 2>&1 | ForEach-Object {
    $Line = "$_"
    Add-Content -LiteralPath $Plan.log_path -Value $Line -Encoding UTF8
    Write-Host $Line
}
$ExitCode = $LASTEXITCODE
if ($null -eq $ExitCode) { $ExitCode = 1 }

# 3. Leave the result for the restarted engine, then start it (the previous executable after a failed build).
Set-Content -LiteralPath $Plan.result_path -Value "{`"build_exit_code`": $ExitCode}" -Encoding ASCII
if (Test-Path -LiteralPath $Plan.executable) {
    $Start = @{ FilePath = $Plan.executable; WorkingDirectory = $Plan.working_directory }
    if ($Plan.argument_line) { $Start.ArgumentList = $Plan.argument_line }
    Start-Process @Start
} else {
    Write-Host "Executable '$($Plan.executable)' is missing after the build; start the engine by hand."
    Read-Host "Press Enter to close"
}
