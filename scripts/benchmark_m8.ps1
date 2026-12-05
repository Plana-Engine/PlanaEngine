param(
    [string]$Preset = "windows-release",
    # 2400 frames = the whole 40 s timeline (all four camera shots and the three cuts).
    [int]$Frames = 2400,
    # Leading frames excluded from timing stats (startup shader compilation, pipeline creation, first uploads).
    [int]$WarmupFrames = 30,
    [int]$Width = 1920,
    [int]$Height = 1080,
    [double]$TargetMinFps = 60.0,
    # Min-spec proxy gate (docs/ROADMAP.md "공통 성능 게이트 기준"): RTX 4060-class 1080p 60 FPS is
    # approximated as <= 6.0 ms GPU frame time on the RTX 5080 reference PC. Pass 0 to disable.
    [double]$MaxGpuFrameMs = 6.0
)

# M8 Exit Criterion benchmark (docs/ROADMAP.md M8, plan D8): the stage timeline showcase (M7 stage with the
# timeline driving the camera shots, cuts and moon light on the audio clock) must hold >= 60 FPS at 1080p within
# the min-spec GPU budget. The beam method chosen in R1 is part of the stage fog profile, so it is measured here.

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $RepoRoot

try {
    $PlanaExe = "build/$Preset/bin/plana.exe"
    if (-not (Test-Path $PlanaExe)) {
        Write-Host "[benchmark_m8] Building preset '$Preset'..." -ForegroundColor Cyan
        powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset $Preset
        if ($LASTEXITCODE -ne 0) {
            throw "Release build failed"
        }
    }

    # Test-only scene (tests/scenes/), loaded by its physical path.
    $Scenes = @((Join-Path $RepoRoot "tests/scenes/m8_stage_timeline.scene.json"))
    foreach ($ScenePath in $Scenes) {
        Write-Host "[benchmark_m8] Running ${Width}x${Height} stage timeline benchmark ($Frames measured + $WarmupFrames warm-up frames) on '$ScenePath'..." -ForegroundColor Cyan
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
        Write-Host ("  Local Lights : {0} | Shadow Tiles : {1} | Froxels : {2} | Beams : {3} | Toon Instances : {4} | Bloom Mips : {5} | DoF : {6}" -f `
            $FrameStats.local_lights, `
            $FrameStats.local_shadow_tiles, `
            $FrameStats.volumetric_froxels, `
            $FrameStats.volumetric_beams, `
            $FrameStats.toon_instances, `
            $FrameStats.bloom_mips_rendered, `
            $FrameStats.depth_of_field_rendered)

        if ([int]$FrameStats.local_lights -lt 100) {
            throw "Benchmark scene '$ScenePath' submitted fewer than 100 local lights!"
        }
        if ([int]$FrameStats.toon_instances -lt 1) {
            throw "Benchmark scene '$ScenePath' rendered no Toon instances (cooked character assets failed to resolve)!"
        }
        if ([int]$FrameStats.volumetric_froxels -lt 1) {
            throw "Benchmark scene '$ScenePath' ran without volumetric fog!"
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
    Write-Host "[benchmark_m8] PASS (>= $TargetMinFps FPS, GPU <= $MaxGpuFrameMs ms at ${Width}x${Height} on the stage timeline)" -ForegroundColor Green
} finally {
    Pop-Location
}
