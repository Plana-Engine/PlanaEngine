# Times particles that write their own places in the list of ray tracing objects: Vulkan and wgpu in turn, about 2 minutes.
# Needs trial_particles.exe (built with wgpu-hal-images.diff) and scene.bin beside it.
# Usage: powershell -ExecutionPolicy Bypass -File bench_particles.ps1
Set-Location $PSScriptRoot
Remove-Item particles_results.jsonl, particles_errors.txt, particles_*.png -ErrorAction SilentlyContinue
$env:TRIAL_WGPU_IMAGES = 'own'
$loads = @(@('objects', 0), @('objects', 2000), @('objects', 20000), @('skinned', 2000))
foreach ($round in 1..3) {
  foreach ($load in $loads) {
    foreach ($api in 'vulkan', 'wgpu-vulkan') {
      & .\trial_particles.exe $api native indirect --rays $load[0] --particles $load[1] --scene scene.bin --size 1920x1080 --frames 1200 2>> particles_errors.txt |
        Add-Content -Encoding utf8 particles_results.jsonl
    }
  }
}
# The pictures of the two must be the same, and the last one, where no ray meets a particle, another.
foreach ($way in @('vulkan', 'objects'), @('wgpu-vulkan', 'objects'), @('vulkan', 'skinned'), @('wgpu-vulkan', 'skinned'), @('wgpu-vulkan', 'nothing')) {
  & .\trial_particles.exe $way[0] native indirect --rays $way[1] --particles 3000 --steps 90 --scene scene.bin --size 1920x1080 --frames 0 --picture "particles_$($way[1])_$($way[0]).png" 2>> particles_errors.txt | Out-Null
}
Get-FileHash -Algorithm MD5 particles_*.png | ForEach-Object { "$($_.Hash) $(Split-Path $_.Path -Leaf)" } | Add-Content -Encoding utf8 particles_results.jsonl
Remove-Item Env:TRIAL_WGPU_IMAGES
Get-Content particles_results.jsonl
