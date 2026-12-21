param(
    # Which gate to run: Pbr (PBR + CSM + IBL + post-process), Toon (look-dev characters, outline, SpringBone,
    # DoF), Stage (night stage timeline: 100+ local lights, volumetric fog, camera cuts), Horror (Stage 3 Horror Sample
    # full escape playtest + indoor flashlight GI, chaser AI, 3D audio and HUD), Ui (the "[ui][perf]" tests' CPU frame
    # times), World (the "[world][perf]" ECS scale report: 1k/10k/100k entities), or All.
    [ValidateSet("All", "Pbr", "Toon", "Stage", "Horror", "Ui", "World")]
    [string]$Benchmark = "All",
    [string]$Preset = "windows-release",
    # Measured frames per scene; 0 uses the benchmark's own count (Stage: 2400 = the whole 40 s timeline).
    [int]$Frames = 0,
    # Leading frames excluded from timing stats (startup shader compilation, pipeline creation, first uploads).
    [int]$WarmupFrames = 30,
    [int]$Width = 1920,
    [int]$Height = 1080,
    [double]$TargetMinFps = 60.0,
    # Min-spec proxy gate (docs/ROADMAP.md "공통 성능 게이트 기준"): RTX 4060-class 1080p 60 FPS is
    # approximated as <= 6.0 ms GPU frame time on the RTX 5080 reference PC. Pass 0 to disable.
    [double]$MaxGpuFrameMs = 6.0
)

# Release 1080p >= 60 FPS gates. Each benchmark renders its scenes headless and fails when the scene did not
# render what it is meant to measure, when the average FPS is below -TargetMinFps, or when the GPU frame time
# is above -MaxGpuFrameMs.

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Push-Location $RepoRoot

# Pbr scene: the local Sponza scene from scripts/capture/fetch_sponza.ps1 when present (gitignored), otherwise a
# generated Sponza-scale colonnade.
function Get-PbrScenePath {
    $SponzaScene = "local/scenes/sponza/sponza_benchmark.scene.json"
    if (Test-Path (Join-Path "content" $SponzaScene)) {
        return "engine://$SponzaScene"
    }
    # Generate a Sponza-scale 16x16 glTF PBR colonnade stress scene (512 PBR submeshes, >140K tris)
    $GeneratedScene = "scratch/pbr_colonnade_stress.scene.json"
    $Entities = [System.Collections.Generic.List[object]]::new()
    $Entities.Add(@{
        uuid = "00000000-0000-4000-8000-000000009001"
        components = @{
            Name = @{ name = "BenchCamera" }
            Camera = @{ is_active = $true }
            Projection = @{ fov_y_deg = 60.0; near_plane_m = 0.1; far_plane_m = 1000.0 }
            Exposure = @{ ev100 = 14.5 }
            FreeFlyCamera = @{}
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
            Name = @{ name = "BenchSunAndSky" }
            Tag = @{ tag = "Environment" }
            # The light shines along its entity's forward, away from the sun at (0.52, 0.78, 0.34).
            Transform = @{
                position = @(0.0, 0.0, 0.0)
                rotation = @(0.7923448, -0.3818565, 0.4286113, 0.2065616)
                scale = @(1.0, 1.0, 1.0)
            }
            DirectionalLight = @{
                color = @(1.0, 0.96, 0.89)
                illuminance_lux = 100000.0
                shadow_cascade_count = 4
                shadow_max_distance_m = 85.0
                shadow_normal_bias_m = 0.025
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
            Name = @{ name = "BenchFloor" }
            Tag = @{ tag = "Environment" }
            Mesh = @{ mesh_asset_path = "engine://primitives/plane"; cast_shadows = $true }
            MaterialOverride = @{ material_asset_path = "engine://materials/checker"; tint_color = @(0.82, 0.84, 0.86, 1.0); uv_scale = @(24.0, 24.0); shading_model = "FromMaterial" }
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
                    Name = @{ name = "Colonnade_$IdCounter" }
                    Tag = @{ tag = "PbrColonnade" }
                    Mesh = @{
                        mesh_asset_path = "engine://models/pbr_test_kit"
                        cast_shadows = $true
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
        schema_version = 4
        scene_name = "pbr_colonnade_stress"
        entities = $Entities
    }
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $GeneratedScene) | Out-Null
    $RootObj | ConvertTo-Json -Depth 8 | Set-Content -Path $GeneratedScene -Encoding UTF8
    return (Resolve-Path $GeneratedScene).Path
}

$Benchmarks = @(
    @{
        Name = "Pbr"
        Title = "PBR + CSM + IBL + post-process"
        Frames = 180
        Scenes = { @(Get-PbrScenePath) }
        Stats = @("instances_submitted", "triangles_submitted", "draw_calls", "shadow_cascades_rendered")
        Check = {
            param($Stats, $ScenePath)
            if ([int]$Stats.triangles_submitted -lt 10000) {
                throw "'$ScenePath' rendered fewer than 10,000 triangles (cooked glTF scene asset failed to resolve)!"
            }
        }
    },
    @{
        Name = "Toon"
        Title = "Toon + post-process"
        Frames = 180
        # The close-up is a test-only scene (tests/scenes/), loaded by its physical path.
        Scenes = { @("engine://scenes/lookdev_day.scene.json", "engine://scenes/lookdev_night.scene.json",
                (Join-Path $RepoRoot "tests/scenes/character_closeup.scene.json")) }
        Stats = @("toon_instances", "outline_instances", "see_through_draws", "bloom_mips_rendered", "depth_of_field_rendered")
        Check = {
            param($Stats, $ScenePath)
            if ([int]$Stats.toon_instances -lt 1 -or -not $Stats.depth_prepass_rendered) {
                throw "'$ScenePath' rendered no Toon instances (cooked character assets failed to resolve)!"
            }
        }
    },
    @{
        Name = "Stage"
        Title = "night stage timeline"
        Frames = 2400
        Scenes = { @((Join-Path $RepoRoot "tests/scenes/stage_timeline.scene.json")) }
        Stats = @("local_lights", "local_shadow_tiles", "volumetric_froxels", "volumetric_beams", "toon_instances", "bloom_mips_rendered", "depth_of_field_rendered")
        Check = {
            param($Stats, $ScenePath)
            if ([int]$Stats.local_lights -lt 100) {
                throw "'$ScenePath' submitted fewer than 100 local lights!"
            }
            if ([int]$Stats.toon_instances -lt 1) {
                throw "'$ScenePath' rendered no Toon instances (cooked character assets failed to resolve)!"
            }
            if ([int]$Stats.volumetric_froxels -lt 1) {
                throw "'$ScenePath' ran without volumetric fog!"
            }
        }
    }
)

# Ui gate: plana_tests.exe "[ui][perf]" logs its best CPU times; each budget is the reference PC's best time
# (2026-12-12) x 1.5 headroom.
$UiBudgets = @(
    @{ Name = "1000 nodes, first layout"; Pattern = 'UI perf: first ([\d.]+) ms'; ReferencePcMs = 2.0 },
    @{ Name = "1000 nodes, nothing changed"; Pattern = 'UI perf: .*unchanged ([\d.]+) ms'; ReferencePcMs = 0.75 },
    @{ Name = "1000 nodes, panel widths changed"; Pattern = 'UI perf: .*, changed ([\d.]+) ms'; ReferencePcMs = 1.45 },
    @{ Name = "500 texts, first frame"; Pattern = 'UI text perf: first ([\d.]+) ms'; ReferencePcMs = 3.0 },
    @{ Name = "500 texts, nothing changed"; Pattern = 'UI text perf: .*unchanged ([\d.]+) ms'; ReferencePcMs = 0.65 },
    @{ Name = "949 bindings changed"; Pattern = 'UI bind perf: .*, ([\d.]+) ms'; ReferencePcMs = 0.85 },
    @{ Name = "999-row list scrolled"; Pattern = 'UI scroll perf: .*, ([\d.]+) ms'; ReferencePcMs = 0.65 }
)

function Invoke-UiBenchmark {
    $TestsExe = "build/$Preset/bin/plana_tests.exe"
    Write-Host "[benchmark] Ui: CPU frame times of the [ui][perf] tests..." -ForegroundColor Cyan
    $Output = (& $TestsExe "[ui][perf]") -join "`n"
    if ($LASTEXITCODE -ne 0) {
        throw "plana_tests.exe [ui][perf] exited with code $LASTEXITCODE"
    }
    foreach ($Budget in $UiBudgets) {
        $Match = [regex]::Match($Output, $Budget.Pattern)
        if (-not $Match.Success) {
            throw "The [ui][perf] tests logged no time for '$($Budget.Name)'"
        }
        $Ms = [double]::Parse($Match.Groups[1].Value, [System.Globalization.CultureInfo]::InvariantCulture)
        $BudgetMs = $Budget.ReferencePcMs * 1.5
        Write-Host ("  {0}: {1:N2} ms (budget {2:N2} ms)" -f $Budget.Name, $Ms, $BudgetMs) -ForegroundColor Green
        if ($Ms -gt $BudgetMs) {
            throw ("UI time {0:N2} ms exceeded the budget {1:N2} ms for '{2}'!" -f $Ms, $BudgetMs, $Budget.Name)
        }
    }
    Write-Host "[benchmark] Ui PASS" -ForegroundColor Green
}

# World report: plana_tests.exe "[world][perf]" logs the best CPU times of spawning, going over, ticking and despawning
# 1k, 10k and 100k entities (tests/world/TestWorldScalePerf.cpp). It has no budget yet: it is the ECS scale baseline,
# and budgets come from its first reference PC run.
function Invoke-WorldBenchmark {
    $TestsExe = "build/$Preset/bin/plana_tests.exe"
    Write-Host "[benchmark] World: CPU times of the [world][perf] tests..." -ForegroundColor Cyan
    $Output = (& $TestsExe "[world][perf]") -join "`n"
    if ($LASTEXITCODE -ne 0) {
        throw "plana_tests.exe [world][perf] exited with code $LASTEXITCODE"
    }
    $Lines = [regex]::Matches($Output, 'World scale perf: [^\r\n]*')
    if ($Lines.Count -lt 4) {
        throw "The [world][perf] tests logged $($Lines.Count) of 4 lines"
    }
    foreach ($Line in $Lines) {
        Write-Host "  $($Line.Value)" -ForegroundColor Green
    }
    Write-Host "[benchmark] World done (no budget yet)" -ForegroundColor Green
}

function Assert-FramePerformanceGate {
    param(
        [Parameter(Mandatory = $true)]$Inspect,
        [Parameter(Mandatory = $true)][string]$Label,
        [string[]]$StatNames = @(),
        [scriptblock]$Check = $null
    )
    $FrameStats = $Inspect.renderer.last_frame_stats
    $AvgCpuFrameMs = [double]$Inspect.performance.frame_wall_time_ms.avg_ms
    $LastGpuFrameMs = [double]$Inspect.performance.gpu.frame_time_ms
    $AvgFps = if ($AvgCpuFrameMs -gt 0.001) { 1000.0 / $AvgCpuFrameMs } else { 0.0 }
    $GpuFps = if ($LastGpuFrameMs -gt 0.001) { 1000.0 / $LastGpuFrameMs } else { 0.0 }

    Write-Host ("  Avg Frame Wall Time : {0:N3} ms ({1:N1} FPS)" -f $AvgCpuFrameMs, $AvgFps) -ForegroundColor Green
    Write-Host ("  Last GPU Frame Time : {0:N3} ms ({1:N1} GPU FPS)" -f $LastGpuFrameMs, $GpuFps) -ForegroundColor Green
    $Ticks = $Inspect.performance.ticks
    Write-Host ("  Fixed Tick CPU Time : avg {0:N3} ms, max {1:N3} ms (budget {2:N3} ms), dropped sim time {3:N3} s" -f [double]$Ticks.avg_tick_ms, [double]$Ticks.max_tick_ms, [double]$Ticks.tick_budget_ms, [double]$Ticks.dropped_sim_time_sec) -ForegroundColor Green
    if ($StatNames.Count -gt 0) {
        Write-Host ("  " + (($StatNames | ForEach-Object { "${_}: $($FrameStats.$_)" }) -join " | "))
    }

    if ($null -ne $Check) {
        & $Check $FrameStats $Label
    }
    if ($AvgFps -lt $TargetMinFps) {
        throw ("FPS {0:N1} fell below target {1:N1} FPS on '{2}'!" -f $AvgFps, $TargetMinFps, $Label)
    }
    if ($MaxGpuFrameMs -gt 0.0) {
        if ($LastGpuFrameMs -le 0.001) {
            throw "GPU timestamps unavailable on '$Label'; cannot evaluate the min-spec GPU budget (pass -MaxGpuFrameMs 0 to skip)."
        }
        if ($LastGpuFrameMs -gt $MaxGpuFrameMs) {
            throw ("GPU frame time {0:N3} ms exceeded the min-spec proxy budget {1:N3} ms on '{2}'!" -f $LastGpuFrameMs, $MaxGpuFrameMs, $Label)
        }
    }
}

function Invoke-HorrorBenchmark {
    $HorrorExe = "build/$Preset/bin/plana_horror_sample.exe"
    $StatNames = @("instances_submitted", "local_lights", "volumetric_froxels", "overlay_draw_calls", "bloom_mips_rendered", "screen_occlusion_rendered")
    New-Item -ItemType Directory -Force -Path "scratch" | Out-Null
    $PlaytestRpcFile = "scratch/horror_benchmark_playtest.rpc"
    $LoadRpcFile = "scratch/horror_benchmark_checkpoint.rpc"
    Set-Content -Path $PlaytestRpcFile -Encoding UTF8 -Value '{"jsonrpc":"2.0","id":1,"method":"playtest_run","params":{"path":"game://playtests/escape.playtest.json"}}'
    Set-Content -Path $LoadRpcFile -Encoding UTF8 -Value '{"jsonrpc":"2.0","id":1,"method":"world_send_request","params":{"type":"LoadGameRequest","fields":{"slot":"checkpoint"}}}'

    Write-Host "[benchmark] Horror (1/2): ${Width}x${Height} full escape playtest ($WarmupFrames warm-up frames)..." -ForegroundColor Cyan
    $PlaytestOut = & $HorrorExe --render --no-validation --no-hot-reload --width $Width --height $Height --warmup-frames $WarmupFrames --rpc-file $PlaytestRpcFile --inspect
    if ($LASTEXITCODE -ne 0) {
        throw "plana_horror_sample.exe escape playtest exited with code $LASTEXITCODE`n$($PlaytestOut | Select-Object -First 3 | Out-String)"
    }
    $PlaytestInspect = (($PlaytestOut | Select-Object -Skip 1) -join "`n") | ConvertFrom-Json
    Assert-FramePerformanceGate -Inspect $PlaytestInspect -Label "horror_sample (escape playtest)" -StatNames $StatNames

    $MeasuredFrames = if ($Frames -gt 0) { $Frames } else { 180 }
    Write-Host "[benchmark] Horror (2/2): ${Width}x${Height} indoor checkpoint slice (chaser AI + flashlight GI + 3D audio + HUD, $MeasuredFrames measured + $WarmupFrames warm-up frames)..." -ForegroundColor Cyan
    $IndoorOut = & $HorrorExe --render --no-validation --no-hot-reload --width $Width --height $Height --frames $MeasuredFrames --warmup-frames $WarmupFrames --rpc-file $LoadRpcFile --inspect
    if ($LASTEXITCODE -ne 0) {
        throw "plana_horror_sample.exe indoor checkpoint slice exited with code $LASTEXITCODE`n$($IndoorOut | Select-Object -First 3 | Out-String)"
    }
    $IndoorInspect = (($IndoorOut | Select-Object -Skip 1) -join "`n") | ConvertFrom-Json
    Assert-FramePerformanceGate -Inspect $IndoorInspect -Label "horror_sample (indoor checkpoint)" -StatNames $StatNames -Check {
        param($FrameStats, $Label)
        if ([int]$FrameStats.local_lights -lt 1 -or [int]$FrameStats.volumetric_froxels -lt 1 -or [int]$FrameStats.overlay_draw_calls -lt 1) {
            throw "'$Label' missed active flashlight, volumetric fog, or HUD draws!"
        }
    }
    Write-Host "[benchmark] Horror PASS (>= $TargetMinFps FPS, GPU <= $MaxGpuFrameMs ms at ${Width}x${Height})" -ForegroundColor Green
}

try {
    $PlanaExe = "build/$Preset/bin/plana.exe"
    if (-not (Test-Path $PlanaExe)) {
        Write-Host "[benchmark] Building preset '$Preset'..." -ForegroundColor Cyan
        powershell -ExecutionPolicy Bypass -File scripts/dev/build.ps1 -Preset $Preset
        if ($LASTEXITCODE -ne 0) {
            throw "Release build failed"
        }
    }

    if ($Benchmark -eq "All" -or $Benchmark -eq "Ui") {
        Invoke-UiBenchmark
    }
    if ($Benchmark -eq "All" -or $Benchmark -eq "World") {
        Invoke-WorldBenchmark
    }

    if ($Benchmark -eq "All" -or $Benchmark -eq "Horror") {
        Invoke-HorrorBenchmark
    }

    foreach ($Entry in $Benchmarks) {
        if ($Benchmark -ne "All" -and $Benchmark -ne $Entry.Name) {
            continue
        }
        $MeasuredFrames = if ($Frames -gt 0) { $Frames } else { $Entry.Frames }
        foreach ($ScenePath in (& $Entry.Scenes)) {
            Write-Host "[benchmark] $($Entry.Name): ${Width}x${Height} $($Entry.Title) ($MeasuredFrames measured + $WarmupFrames warm-up frames) on '$ScenePath'..." -ForegroundColor Cyan
            $RawJson = & $PlanaExe --render --no-validation --no-hot-reload --content-root content --scene $ScenePath --width $Width --height $Height --frames $MeasuredFrames --warmup-frames $WarmupFrames --inspect
            if ($LASTEXITCODE -ne 0) {
                throw "plana.exe exited with code $LASTEXITCODE on '$ScenePath'"
            }

            $Inspect = ($RawJson -join "`n") | ConvertFrom-Json
            Assert-FramePerformanceGate -Inspect $Inspect -Label $ScenePath -StatNames $Entry.Stats -Check $Entry.Check
        }
        Write-Host "[benchmark] $($Entry.Name) PASS (>= $TargetMinFps FPS, GPU <= $MaxGpuFrameMs ms at ${Width}x${Height})" -ForegroundColor Green
    }
} finally {
    Pop-Location
}
