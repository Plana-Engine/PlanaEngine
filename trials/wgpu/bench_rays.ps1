# Times ray tracing in the trial scene, about 6 minutes: Vulkan and wgpu in turn, three rounds, results in rays_results.jsonl.
# Needs scene.bin beside it. Usage: powershell -ExecutionPolicy Bypass -File bench_rays.ps1
Set-Location $PSScriptRoot
New-Item -ItemType Directory -Force rays_pictures | Out-Null
Remove-Item rays_results.jsonl, rays_errors.txt, rays_long.txt -ErrorAction SilentlyContinue
$ways = @(
  @('vulkan', 'native', 'indirect'), @('wgpu-vulkan', 'native', 'indirect'),
  @('vulkan', 'native', 'indirect', '--rays', 'nothing'), @('wgpu-vulkan', 'native', 'indirect', '--rays', 'nothing'),
  @('vulkan', 'native', 'indirect', '--rays', 'objects'), @('wgpu-vulkan', 'native', 'indirect', '--rays', 'objects'),
  @('vulkan', 'native', 'indirect', '--rays', 'skinned'), @('wgpu-vulkan', 'native', 'indirect', '--rays', 'skinned'),
  @('vulkan', 'native', 'indirect', '--rays', 'skinned-rebuilt'))
foreach ($way in $ways) {
  $name = ($way -join '_') -replace '--', ''
  & .\trial_rays.exe @way --scene scene.bin --size 1920x1080 --frames 0 --picture "rays_pictures\$name.png" 2>> rays_errors.txt | Out-Null
  "$name exit $LASTEXITCODE" | Add-Content -Encoding utf8 rays_long.txt
}
foreach ($round in 1..3) {
  foreach ($size in '1920x1080', '2560x1440') {
    foreach ($way in $ways) {
      & .\trial_rays.exe @way --scene scene.bin --size $size --frames 1200 2>> rays_errors.txt | Add-Content -Encoding utf8 rays_results.jsonl
    }
  }
}
# The long run: does memory grow, does it stay alive?
foreach ($api in 'vulkan', 'wgpu-vulkan') {
  $run = Start-Process .\trial_rays.exe -ArgumentList "$api native indirect --rays skinned --scene scene.bin --size 1920x1080 --frames 20000 --picture rays_pictures\long_$api.png" -PassThru -NoNewWindow -RedirectStandardOutput "rays_long_$api.jsonl"
  $null = $run.Handle
  while (-not $run.WaitForExit(5000)) {
    $run.Refresh()
    "$api $([int]($run.PrivateMemorySize64 / 1MB)) MB, GPU $(nvidia-smi --query-gpu=memory.used --format=csv,noheader)" | Add-Content -Encoding utf8 rays_long.txt
  }
  "$api exit $($run.ExitCode)" | Add-Content -Encoding utf8 rays_long.txt
}
"done: $((Get-Content rays_results.jsonl).Count) lines"
