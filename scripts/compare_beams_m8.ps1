param(
    [string]$Preset = "windows-release",
    [int]$Frames = 180,
    # Leading frames excluded from timing stats (startup shader compilation, pipeline creation, first uploads).
    [int]$WarmupFrames = 30,
    [int]$Width = 1920,
    [int]$Height = 1080,
    # Frames rendered before each screenshot (lets TAA / fog history settle).
    [int]$CaptureFrames = 60
)

# M8 R1 beam method comparison (docs/ROADMAP.md M8 first step). Renders the M7 stage showcase with every
# candidate beam method (Raymarch, RaymarchHalf, Mesh, Analytic) at 16 and 32 beams on the mid-distance cut, and
# 16 beams on a close cut (heroine upper body + a few beams) and on "backlit" and "side" cuts that lower the key
# spot so the heroine's shadow shaft shows in its beam, and records:
#   - GPU frame time (last measured frame) and wall frame time per method / beam count,
#   - a screenshot per method and cut for the image comparison.
# Output: build/beam_compare/results.md (table) and build/beam_compare/*.png.
# Temporary scene variants (only the fog profile and camera differ) are written to build/beam_compare/scenes/.

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $RepoRoot

try {
    $PlanaExe = "build/$Preset/bin/plana.exe"
    if (-not (Test-Path $PlanaExe)) {
        Write-Host "[compare_beams_m8] Building preset '$Preset'..." -ForegroundColor Cyan
        powershell -ExecutionPolicy Bypass -File scripts/build.ps1 -Preset $Preset
        if ($LASTEXITCODE -ne 0) {
            throw "Release build failed"
        }
    }

    $OutDir = "build/beam_compare"
    $SceneDir = "$OutDir/scenes"
    New-Item -ItemType Directory -Force -Path $SceneDir | Out-Null

    $SourceScene = Get-Content -Raw "content/scenes/m7_stage_showcase.scene.json"
    $Methods = @("raymarch", "half", "mesh", "analytic")
    # Close cut: in front of the heroine at chest height, same heading as the showcase camera.
    # Side and backlit cuts move the key spot (shadow-casting) down to 2.6 m at stage front right, aimed at the
    # heroine's chest, with volumetric_scale 3 so its beam stands out of the haze (from the showcase's 5.6 m
    # near-vertical key the shadow wedge is ~1 m and drowns in the beam). Backlit looks from upstage left back along
    # the beam into the light, so the view ray runs inside the heroine's shadow and shows the shaft (the cut to judge
    # beam shadows on); side shows the whole key beam from house left (a staging cut; the shaft hides behind her).
    $LowKeySpot = @{ Position = "[3.2, 2.6, 3.2]"; Rotation = "[-0.3794741, -0.049457, 0.9161316, -0.1193999]"; VolumetricScale = "3.0" }
    $Cuts = @(
        @{ Name = "mid"; Position = $null; Rotation = $null; KeySpot = $null; Counts = @(16, 32) },
        @{ Name = "close"; Position = "[0.55, 1.45, 2.4]"; Rotation = $null; KeySpot = $null; Counts = @(16) },
        @{ Name = "backlit"; Position = "[-2.0, 1.5, -3.0]"; Rotation = "[0.9482574, -0.0284222, 0.3160858, 0.0094741]"; KeySpot = $LowKeySpot; Counts = @(16) },
        @{ Name = "side"; Position = "[-3.6, 1.2, -0.6]"; Rotation = "[0.8239086, -0.0580882, 0.5623419, 0.0396469]"; KeySpot = $LowKeySpot; Counts = @(16) }
    )

    function New-SceneVariant([string]$Profile, [string]$CameraPosition, [string]$CameraRotation, $KeySpot, [string]$Path) {
        $Text = $SourceScene -replace '"fog_profile": "stage_show"', ('"fog_profile": "' + $Profile + '"')
        if ($KeySpot) {
            $Text = $Text -replace '"position": \[1\.2, 5\.6, 4\.0\]', ('"position": ' + $KeySpot.Position)
            $Text = $Text -replace '"rotation": \[-0\.1344136, -0\.0549531, 0\.9158183, -0\.3744194\]', ('"rotation": ' + $KeySpot.Rotation)
            # The key spot is the only toon key light; its volumetric_scale follows that flag.
            $Text = $Text -replace '("toon_key_light": true,\s*"volumetric_scale": )1\.0', ('${1}' + $KeySpot.VolumetricScale)
        }
        if ($CameraPosition) {
            $Text = $Text -replace '"position": \[1\.6, 1\.75, 6\.8\]', ('"position": ' + $CameraPosition)
        }
        if ($CameraRotation) {
            $Text = $Text -replace '"rotation": \[-0\.1152619, -0\.0024738, 0\.9931034, -0\.0213145\]', ('"rotation": ' + $CameraRotation)
        }
        Set-Content -Path $Path -Value $Text -Encoding UTF8
    }

    $Rows = @()
    foreach ($Cut in $Cuts) {
        foreach ($Count in $Cut.Counts) {
            foreach ($Method in $Methods) {
                $Profile = "stage_show_beams${Count}_$Method"
                $ScenePath = "$SceneDir/$($Cut.Name)_${Count}_$Method.scene.json"
                New-SceneVariant $Profile $Cut.Position $Cut.Rotation $Cut.KeySpot $ScenePath

                Write-Host "[compare_beams_m8] $($Cut.Name) cut, $Count beams, $Method..." -ForegroundColor Cyan
                $RawJson = & $PlanaExe --headless --render --no-validation --no-hot-reload --content-root content --scene $ScenePath --width $Width --height $Height --frames $Frames --warmup-frames $WarmupFrames --inspect
                if ($LASTEXITCODE -ne 0) {
                    throw "plana.exe exited with code $LASTEXITCODE on '$ScenePath'"
                }
                $Inspect = ($RawJson -join "`n") | ConvertFrom-Json
                $Stats = $Inspect.renderer.last_frame_stats
                $GpuMs = [double]$Stats.gpu_frame_time_ms
                $WallMs = [double]$Inspect.stats.avg_frame_time_ms

                $Png = "$OutDir/$($Cut.Name)_${Count}_$Method.png"
                & $PlanaExe --headless --no-hot-reload --content-root content --scene $ScenePath --width $Width --height $Height --frames $CaptureFrames --capture $Png | Out-Null
                if ($LASTEXITCODE -ne 0) {
                    throw "Capture failed on '$ScenePath'"
                }

                Write-Host ("  GPU {0:N3} ms | wall {1:N3} ms | beams {2} | {3}" -f $GpuMs, $WallMs, $Stats.volumetric_beams, $Png) -ForegroundColor Green
                $Rows += [pscustomobject]@{
                    Cut = $Cut.Name; Beams = $Count; Method = $Method; GpuMs = $GpuMs; WallMs = $WallMs
                    DrawnBeams = $Stats.volumetric_beams; Image = (Split-Path -Leaf $Png)
                }
            }
        }
    }

    # Froxel-only baseline (the current stage_show default) for the GPU cost of the beams themselves.
    $BaselineScene = "$SceneDir/mid_froxels.scene.json"
    New-SceneVariant "stage_show" $null $null $null $BaselineScene
    $RawJson = & $PlanaExe --headless --render --no-validation --no-hot-reload --content-root content --scene $BaselineScene --width $Width --height $Height --frames $Frames --warmup-frames $WarmupFrames --inspect
    $Baseline = (($RawJson -join "`n") | ConvertFrom-Json).renderer.last_frame_stats.gpu_frame_time_ms

    $Lines = @(
        "# M8 R1 beam comparison (${Width}x${Height}, $Preset)",
        "",
        ("Froxels only (stage_show): GPU {0:N3} ms" -f [double]$Baseline),
        "",
        "| Cut | Beams | Method | GPU ms | Beam cost ms | Wall ms | Drawn beams | Image |",
        "| --- | ---: | --- | ---: | ---: | ---: | ---: | --- |"
    )
    foreach ($Row in $Rows) {
        $Lines += ("| {0} | {1} | {2} | {3:N3} | {4:N3} | {5:N3} | {6} | {7} |" -f $Row.Cut, $Row.Beams, $Row.Method, $Row.GpuMs, ($Row.GpuMs - [double]$Baseline), $Row.WallMs, $Row.DrawnBeams, $Row.Image)
    }
    Set-Content -Path "$OutDir/results.md" -Value ($Lines -join "`n") -Encoding UTF8
    Write-Host ""
    $Lines | ForEach-Object { Write-Host $_ }
    Write-Host ""
    Write-Host "[compare_beams_m8] Wrote $OutDir/results.md and the screenshots next to it." -ForegroundColor Green
} finally {
    Pop-Location
}
