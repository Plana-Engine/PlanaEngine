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

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $RepoRoot

try {
    $PlanaExe = "build/$Preset/bin/plana.exe"
    if (-not (Test-Path $PlanaExe)) {
        Write-Host "[benchmark_m3] Building preset '$Preset'..." -ForegroundColor Cyan
        powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset $Preset
        if ($LASTEXITCODE -ne 0) {
            throw "Release build failed"
        }
    }

    # Written by scripts/fetch_sponza.ps1 (gitignored local-only scene); passed as an engine:// VFS path under --content-root.
    $SponzaScene = "local/scenes/sponza/sponza_benchmark.scene.json"
    $ScenePath = "engine://$SponzaScene"
    if (-not (Test-Path (Join-Path "content" $SponzaScene))) {
        # Generate a Sponza-scale 16x16 glTF PBR colonnade stress scene (512 PBR submeshes, >140K tris)
        $GeneratedScene = "scratch/m3_colonnade_stress.scene.json"
        $Entities = [System.Collections.Generic.List[object]]::new()
        $Entities.Add(@{
            uuid = "00000000-0000-4000-8000-000000009001"
            components = @{
                Name = @{ name = "BenchCamera"; tag = "FreeCamera" }
                Camera = @{ exposure_ev100 = 14.5; fov_y_degrees = 60.0; near_plane = 0.1; far_plane = 1000.0; primary = $true }
                Transform = @{
                    position = @(0.0, 7.5, 22.0)
                    rotation = @(0.0, 0.0, 0.9807853, -0.1950903)
                    scale = @(1.0, 1.0, 1.0)
                }
            }
        })
        $Entities.Add(@{
            uuid = "00000000-0000-4000-8000-000000009002"
            components = @{
                Name = @{ name = "BenchSunAndSky"; tag = "Environment" }
                DirectionalLight = @{
                    color = @(1.0, 0.96, 0.89)
                    illuminance_lux = 100000.0
                    sun_direction = @(0.52, 0.78, 0.34)
                    shadow_cascade_count = 4
                    shadow_map_resolution = 1024
                    shadow_max_distance = 85.0
                    shadow_normal_bias = 0.025
                }
                Environment = @{
                    sky_zenith_color = @(0.09, 0.26, 0.68)
                    sky_horizon_color = @(0.58, 0.75, 0.95)
                    ground_color = @(0.15, 0.14, 0.13)
                    sky_luminance_nits = 27800.0
                }
            }
        })
        $Entities.Add(@{
            uuid = "00000000-0000-4000-8000-000000009003"
            components = @{
                Name = @{ name = "BenchFloor"; tag = "Environment" }
                StaticMesh = @{ mesh_asset_path = "engine://primitives/plane"; material_override_path = "engine://materials/checker"; tint_color = @(0.82, 0.84, 0.86, 1.0); uv_scale = @(24.0, 24.0); visible = $true; wireframe_debug = $false }
                Transform = @{ position = @(0.0, 0.0, 0.0); rotation = @(1.0, 0.0, 0.0, 0.0); scale = @(80.0, 1.0, 80.0) }
            }
        })

        $IdCounter = 1
        for ($Gz = 0; $Gz -lt 16; $Gz++) {
            for ($Gx = 0; $Gx -lt 16; $Gx++) {
                $Px = ($Gx - 7.5) * 2.8
                $Pz = ($Gz - 7.5) * 2.8
                $Uuid = ("00000000-0000-4000-9000-{0:x12}" -f $IdCounter)
                $IdCounter++
                $Entities.Add(@{
                    uuid = $Uuid
                    components = @{
                        Name = @{ name = "Colonnade_$IdCounter"; tag = "PbrColonnade" }
                        StaticMesh = @{
                            mesh_asset_path = "pbr_test_kit"
                            material_override_path = ""
                            tint_color = @(1.0, 1.0, 1.0, 1.0)
                            uv_scale = @(1.0, 1.0)
                            shading_override = "FromMaterial"
                            cast_shadows = $true
                            visible = $true
                        }
                        Transform = @{
                            position = @([double]$Px, 0.0, [double]$Pz)
                            rotation = @(1.0, 0.0, 0.0, 0.0)
                            scale = @(1.0, 1.0, 1.0)
                        }
                    }
                })
            }
        }

        $RootObj = @{
            schema_version = 3
            scene_name = "m3_colonnade_stress"
            entities = $Entities
        }
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $GeneratedScene) | Out-Null
        $RootObj | ConvertTo-Json -Depth 8 | Set-Content -Path $GeneratedScene -Encoding UTF8
        $ScenePath = (Resolve-Path $GeneratedScene).Path
    }

    Write-Host "[benchmark_m3] Running ${Width}x${Height} PBR+CSM+IBL+PostFX benchmark ($Frames measured + $WarmupFrames warm-up frames) on '$ScenePath'..." -ForegroundColor Cyan
    $RawJson = & $PlanaExe --headless --render --no-validation --no-hot-reload --content-root content --scene $ScenePath --width $Width --height $Height --frames $Frames --warmup-frames $WarmupFrames --inspect
    if ($LASTEXITCODE -ne 0) {
        throw "plana.exe exited with code $LASTEXITCODE"
    }

    $Inspect = ($RawJson -join "`n") | ConvertFrom-Json
    $AvgCpuFrameMs = [double]$Inspect.stats.avg_frame_time_ms
    $LastGpuFrameMs = [double]$Inspect.renderer.last_frame_stats.gpu_frame_time_ms
    $AvgFps = if ($AvgCpuFrameMs -gt 0.001) { 1000.0 / $AvgCpuFrameMs } else { 0.0 }
    $GpuFps = if ($LastGpuFrameMs -gt 0.001) { 1000.0 / $LastGpuFrameMs } else { 0.0 }

    Write-Host ("  Avg Frame Wall Time : {0:N3} ms ({1:N1} FPS)" -f $AvgCpuFrameMs, $AvgFps) -ForegroundColor Green
    Write-Host ("  Last GPU Frame Time : {0:N3} ms ({1:N1} GPU FPS)" -f $LastGpuFrameMs, $GpuFps) -ForegroundColor Green
    Write-Host ("  Instances Submitted : {0} | Triangles : {1} | Draw Calls : {2} | Shadow Cascades : {3}" -f `
        $Inspect.renderer.last_frame_stats.instances_submitted, `
        $Inspect.renderer.last_frame_stats.triangles_submitted, `
        $Inspect.renderer.last_frame_stats.draw_calls, `
        $Inspect.renderer.last_frame_stats.shadow_cascades_rendered)

    if ([int]$Inspect.renderer.last_frame_stats.triangles_submitted -lt 10000) {
        throw "Benchmark rendered fewer than 10,000 triangles on '$ScenePath' (cooked glTF scene asset failed to resolve)!"
    }
    if ($AvgFps -lt $TargetMinFps) {
        throw ("Benchmark FPS {0:N1} fell below target {1:N1} FPS!" -f $AvgFps, $TargetMinFps)
    }
    if ($MaxGpuFrameMs -gt 0.0) {
        if ($LastGpuFrameMs -le 0.001) {
            throw "GPU timestamps unavailable; cannot evaluate the min-spec GPU budget (pass -MaxGpuFrameMs 0 to skip)."
        }
        if ($LastGpuFrameMs -gt $MaxGpuFrameMs) {
            throw ("GPU frame time {0:N3} ms exceeded the min-spec proxy budget {1:N3} ms!" -f $LastGpuFrameMs, $MaxGpuFrameMs)
        }
    }
    Write-Host "[benchmark_m3] PASS (>= $TargetMinFps FPS, GPU <= $MaxGpuFrameMs ms at ${Width}x${Height})" -ForegroundColor Green
} finally {
    Pop-Location
}
