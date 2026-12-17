# EXPERIMENT (character indirect occlusion comparison, not for merge).
# Runs the horror sample three times per mode (none / capsule / rtao) from the same scripted view:
# capture.rpc saves the lit image and the ScreenOcclusion view, perf.rpc prints perf_inspect 10 times.
param([Parameter(Mandatory = $true)][string]$Exe, [string]$Out = "$PSScriptRoot\out")
foreach ($Mode in @("none", "capsule", "rtao")) {
    $Dir = Join-Path $Out $Mode
    New-Item -ItemType Directory -Force -Path $Dir | Out-Null
    $env:PLANA_CHARACTER_AO = $Mode
    & $Exe --render --no-validation --width 1920 --height 1080 --capture-dir $Dir --rpc-file "$PSScriptRoot\capture.rpc" *> (Join-Path $Dir "capture.log")
    & $Exe --render --no-validation --width 1920 --height 1080 --rpc-file "$PSScriptRoot\perf.rpc" *> (Join-Path $Dir "perf.log")
}
Remove-Item Env:\PLANA_CHARACTER_AO
