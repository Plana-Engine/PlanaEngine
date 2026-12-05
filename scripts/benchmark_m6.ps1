param(
    [string]$Preset = "windows-release",
    [int]$Frames = 180,
    # Leading frames excluded from timing stats (startup shader compilation, pipeline creation, first uploads).
    [int]$WarmupFrames = 30,
    [int]$Width = 1920,
    [int]$Height = 1080,
    [double]$TargetMinFps = 60.0,
    # Min-spec proxy gate (docs/ROADMAP.md "공통 성능 게이트 기준"): RTX 4060-class 1080p 60 FPS is
    # approximated as <= 6.0 ms GPU frame time on the RTX 5080 reference PC. Pass 0 to disable.
    [double]$MaxGpuFrameMs = 6.0
)

# M6 Exit Criterion benchmark: the toon character under the day sun and the night key spot (look-dev
# scenes) and the close-up with Bokeh DoF must hold >= 60 FPS at 1080p with Toon sub-profiles, the
# depth/stencil prepass, CharacterOutlinePass, SpringBone, bloom, and color grading all active.

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $RepoRoot

try {
    $PlanaExe = "build/$Preset/bin/plana.exe"
    if (-not (Test-Path $PlanaExe)) {
        Write-Host "[benchmark_m6] Building preset '$Preset'..." -ForegroundColor Cyan
        powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset $Preset
        if ($LASTEXITCODE -ne 0) {
            throw "Release build failed"
        }
    }

    # The close-up is a test-only scene (tests/scenes/), loaded by its physical path.
    $Scenes = @("engine://scenes/lookdev_day.scene.json", "engine://scenes/lookdev_night.scene.json",
        (Join-Path $RepoRoot "tests/scenes/m6_character_closeup.scene.json"))
    foreach ($ScenePath in $Scenes) {
        Write-Host "[benchmark_m6] Running ${Width}x${Height} Toon + PostFX benchmark ($Frames measured + $WarmupFrames warm-up frames) on '$ScenePath'..." -ForegroundColor Cyan
        $RawJson = & $PlanaExe --headless --render --no-validation --no-hot-reload --content-root content --scene $ScenePath --width $Width --height $Height --frames $Frames --warmup-frames $WarmupFrames --inspect
        if ($LASTEXITCODE -ne 0) {
            throw "plana.exe exited with code $LASTEXITCODE on '$ScenePath'"
        }

        $Inspect = ($RawJson -join "`n") | ConvertFrom-Json
        $FrameStats = $Inspect.renderer.last_frame_stats
        $AvgCpuFrameMs = [double]$Inspect.stats.avg_frame_time_ms
        $LastGpuFrameMs = [double]$FrameStats.gpu_frame_time_ms
        $AvgFps = if ($AvgCpuFrameMs -gt 0.001) { 1000.0 / $AvgCpuFrameMs } else { 0.0 }
        $GpuFps = if ($LastGpuFrameMs -gt 0.001) { 1000.0 / $LastGpuFrameMs } else { 0.0 }

        Write-Host ("  Avg Frame Wall Time : {0:N3} ms ({1:N1} FPS)" -f $AvgCpuFrameMs, $AvgFps) -ForegroundColor Green
        Write-Host ("  Last GPU Frame Time : {0:N3} ms ({1:N1} GPU FPS)" -f $LastGpuFrameMs, $GpuFps) -ForegroundColor Green
        Write-Host ("  Toon Instances : {0} | Outline : {1} | See-Through Draws : {2} | Bloom Mips : {3} | DoF : {4}" -f `
            $FrameStats.toon_instances, `
            $FrameStats.outline_instances, `
            $FrameStats.see_through_draws, `
            $FrameStats.bloom_mips_rendered, `
            $FrameStats.depth_of_field_rendered)

        if ([int]$FrameStats.toon_instances -lt 1 -or -not $FrameStats.depth_prepass_rendered) {
            throw "Benchmark scene '$ScenePath' rendered no Toon instances (cooked character assets failed to resolve)!"
        }
        if ($AvgFps -lt $TargetMinFps) {
            throw ("Benchmark FPS {0:N1} fell below target {1:N1} FPS on '{2}'!" -f $AvgFps, $TargetMinFps, $ScenePath)
        }
        if ($MaxGpuFrameMs -gt 0.0) {
            if ($LastGpuFrameMs -le 0.001) {
                throw "GPU timestamps unavailable on '$ScenePath'; cannot evaluate the min-spec GPU budget (pass -MaxGpuFrameMs 0 to skip)."
            }
            if ($LastGpuFrameMs -gt $MaxGpuFrameMs) {
                throw ("GPU frame time {0:N3} ms exceeded the min-spec proxy budget {1:N3} ms on '{2}'!" -f $LastGpuFrameMs, $MaxGpuFrameMs, $ScenePath)
            }
        }
    }
    Write-Host "[benchmark_m6] PASS (>= $TargetMinFps FPS, GPU <= $MaxGpuFrameMs ms at ${Width}x${Height} on all $($Scenes.Count) scenes)" -ForegroundColor Green
} finally {
    Pop-Location
}
