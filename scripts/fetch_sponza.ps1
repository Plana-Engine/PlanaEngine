param(
    [string]$CookerExe = "build/windows-release/bin/plana_cooker.exe",
    # Downloaded model (gitignored) and its benchmark scene (gitignored local-only scene).
    [string]$OutputModelDir = "content/models/sponza",
    [string]$OutputScenePath = "content/local/scenes/sponza/sponza_benchmark.scene.json",
    [string]$CookedOutDir = "content/cooked"
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $RepoRoot

try {
    if (-not (Test-Path $CookerExe)) {
        $FallbackDebug = "build/windows-debug/bin/plana_cooker.exe"
        if (Test-Path $FallbackDebug) {
            $CookerExe = $FallbackDebug
        } else {
            throw "plana_cooker.exe not found. Build windows-release or windows-debug first."
        }
    }

    $GltfFile = Join-Path $OutputModelDir "glTF/Sponza.gltf"
    if (-not (Test-Path $GltfFile)) {
        Write-Host "[fetch_sponza] Cloning KhronosGroup glTF-Sample-Assets sparse Sponza..." -ForegroundColor Cyan
        New-Item -ItemType Directory -Force -Path $OutputModelDir | Out-Null
        $TempRepo = Join-Path $OutputModelDir "_gltf_sparse_tmp"
        if (Test-Path $TempRepo) {
            Remove-Item -Recurse -Force $TempRepo
        }
        git clone --depth 1 --filter=blob:none --sparse https://github.com/KhronosGroup/glTF-Sample-Assets.git $TempRepo
        Push-Location $TempRepo
        git sparse-checkout set Models/Sponza/glTF
        Pop-Location
        New-Item -ItemType Directory -Force -Path (Join-Path $OutputModelDir "glTF") | Out-Null
        Copy-Item -Path (Join-Path $TempRepo "Models/Sponza/glTF/*") -Destination (Join-Path $OutputModelDir "glTF") -Recurse -Force
        Remove-Item -Recurse -Force $TempRepo
    }

    Write-Host "[fetch_sponza] Cooking Sponza.gltf into $CookedOutDir..." -ForegroundColor Cyan
    & $CookerExe --input $GltfFile --output $CookedOutDir --prefix "engine://models/sponza"
    if ($LASTEXITCODE -ne 0) {
        throw "plana_cooker failed with exit code $LASTEXITCODE"
    }

    $SceneJson = @"
{
  "schema_version": 3,
  "scene_name": "sponza_benchmark",
  "entities": [
    {
      "uuid": "00000000-0000-4000-8000-000000000101",
      "components": {
        "Camera": {
          "exposure_ev100": 14.5,
          "far_plane": 1500.0,
          "fov_y_degrees": 60.0,
          "near_plane": 0.1,
          "primary": true
        },
        "Name": {
          "name": "MainCamera",
          "tag": "FreeCamera"
        },
        "Transform": {
          "local_offset": [0.0, 0.0, 0.0],
          "local_rotation": [1.0, 0.0, 0.0, 0.0],
          "parent_uuid": "00000000-0000-0000-0000-000000000000",
          "position": [-8.5, 2.2, 0.0],
          "rotation": [0.70710677, 0.0, 0.70710677, 0.0],
          "scale": [1.0, 1.0, 1.0]
        }
      }
    },
    {
      "uuid": "00000000-0000-4000-8000-000000000102",
      "components": {
        "DirectionalLight": {
          "color": [1.0, 0.96, 0.88],
          "illuminance_lux": 117000.0,
          "shadow_cascade_count": 4,
          "shadow_map_resolution": 1024,
          "shadow_max_distance": 90.0,
          "shadow_normal_bias": 0.02,
          "sun_direction": [0.32, 0.92, 0.22]
        },
        "Environment": {
          "ground_color": [0.16, 0.14, 0.12],
          "sky_luminance_nits": 27800.0,
          "sky_horizon_color": [0.62, 0.76, 0.95],
          "sky_zenith_color": [0.12, 0.30, 0.72]
        },
        "Name": {
          "name": "SunAndSky",
          "tag": "Lighting"
        }
      }
    },
    {
      "uuid": "00000000-0000-4000-8000-000000000103",
      "components": {
        "Name": {
          "name": "SponzaAtrium",
          "tag": "Architecture"
        },
        "StaticMesh": {
          "cast_shadows": true,
          "material_override_path": "",
          "mesh_asset_path": "engine://models/sponza",
          "shading_override": "FromMaterial",
          "tint_color": [1.0, 1.0, 1.0, 1.0],
          "uv_scale": [1.0, 1.0],
          "visible": true
        },
        "Transform": {
          "local_offset": [0.0, 0.0, 0.0],
          "local_rotation": [1.0, 0.0, 0.0, 0.0],
          "parent_uuid": "00000000-0000-0000-0000-000000000000",
          "position": [0.0, 0.0, 0.0],
          "rotation": [1.0, 0.0, 0.0, 0.0],
          "scale": [1.0, 1.0, 1.0]
        }
      }
    }
  ]
}
"@
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $OutputScenePath) | Out-Null
    Set-Content -Path $OutputScenePath -Value $SceneJson -Encoding UTF8
    Write-Host "[fetch_sponza] Ready! Run scripts/benchmark.ps1 -Benchmark Pbr to benchmark 1080p PBR." -ForegroundColor Green
} finally {
    Pop-Location
}
