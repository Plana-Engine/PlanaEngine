#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/render/RenderSettings.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::render_extract {

struct RenderTuningParams {
    static constexpr std::string_view TuningName = "render";

    render::ToneMapOperator ToneMapper = render::ToneMapOperator::Neutral;
    render::AntiAliasingMode AntiAliasing = render::AntiAliasingMode::Taa;

    bool AutoExposureEnabled = true;
    f32 ExposureAdaptationSpeed = 3.0f;

    bool GpuCullingEnabled = true;
    bool OcclusionCullingEnabled = true;

    i32 SunShadowMapResolution = 2048;
    i32 LocalShadowMaxLights = 8;
    i32 LocalShadowAtlasResolution = 2048;
    i32 MaxDecals = 256;
    f32 MeshLodDistanceScale = 1.0f;
    i32 ForceMeshLod = -1;

    render::ScreenReflectionQuality ScreenReflectionQuality = render::ScreenReflectionQuality::Off;
    f32 ScreenReflectionMaxRoughness = 0.5f;
    f32 ScreenReflectionMaxDistanceM = 30.0f;
    f32 ScreenReflectionThicknessM = 0.15f;

    bool GiEnabled = true;
    i32 GiProbesPerFrame = 2048;

    render::VisualizationMode VisualizationMode = render::VisualizationMode::Lit;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    void ApplyTo(render::RenderPostProcessSettings& Settings) const;
};

struct ToonComponent {
    render::RenderToonRampRow RampDefault{};
    render::RenderToonRampRow RampSkin{
        .ShadowThreshold = 0.50f,
        .ShadowSoftness = 0.035f,
        .DeepShadowThreshold = 0.14f,
        .DeepShadowSoftness = 0.10f,
        .ShadowTint = {0.88f, 0.66f, 0.66f},
        .DeepShadowTint = {0.70f, 0.50f, 0.56f},
    };
    render::RenderToonRampRow RampHair{
        .ShadowThreshold = 0.48f,
        .ShadowSoftness = 0.06f,
        .DeepShadowThreshold = 0.16f,
        .DeepShadowSoftness = 0.12f,
        .ShadowTint = {0.62f, 0.56f, 0.70f},
        .DeepShadowTint = {0.42f, 0.38f, 0.54f},
    };

    render::ToonShadingParams Shading{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    [[nodiscard]] render::RenderToonSettings ToRenderSettings() const;
};

struct PostProcessComponent {
    f32 ExposureCompensationEv = 0.0f;
    f32 AutoExposureMinCompensationEv = -2.737f;
    f32 AutoExposureMaxCompensationEv = 2.0f;

    f32 DofMaxCocRadiusPixels = 14.0f;

    bool MotionBlurEnabled = false;
    f32 MotionBlurShutterFraction = 0.5f;
    f32 MotionBlurMaxRadiusPixels = 24.0f;
    u32 MotionBlurSampleCount = 12;

    bool BloomEnabled = false;
    f32 BloomThreshold = 1.0f;
    f32 BloomSoftKnee = 0.5f;
    f32 BloomIntensity = 0.06f;
    f32 BloomScatter = 0.7f;
    u32 BloomMipCount = 5;
    f32 BloomDiffusionStrength = 0.0f;
    f32 BloomDiffusionScatterFraction = 0.8f;

    bool ColorGradingEnabled = false;
    core::Vec3 ShadowTint{1.0f, 1.0f, 1.0f};
    core::Vec3 MidtoneTint{1.0f, 1.0f, 1.0f};
    core::Vec3 HighlightTint{1.0f, 1.0f, 1.0f};
    f32 ShadowMidPivot = 0.25f;
    f32 MidHighlightPivot = 0.65f;
    f32 Saturation = 1.0f;
    f32 Contrast = 1.0f;
    core::ColorLutPath LutPath;
    f32 LutStrength = 1.0f;

    bool AoEnabled = false;
    f32 AoRadiusM = 0.75f;
    f32 AoFalloffRange = 0.6f;
    f32 AoPower = 1.6f;
    u32 AoSliceCount = 2;
    u32 AoStepsPerSlice = 4;

    f32 VignetteStrength = 0.0f;
    f32 VignetteStartFraction = 0.4f;
    f32 FilmGrainStrength = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    void ApplyTo(render::RenderPostProcessSettings& Settings) const;
};

struct FogComponent {
    bool FogEnabled = false;
    f32 FogDensity = 0.0f;
    f32 HeightFogDensity = 0.0f;
    f64 HeightFogBaseY = 0.0;
    f32 HeightFogFalloff = 0.5f;
    core::Vec3 FogAlbedo{1.0f, 1.0f, 1.0f};
    f32 Anisotropy = 0.3f;
    f32 SunScatterScale = 1.0f;
    f32 LocalLightScatterScale = 1.0f;
    core::Vec3 AmbientRadiance{0.0f, 0.0f, 0.0f};
    f32 MaxDistanceM = 64.0f;
    u32 FroxelTileSizePixels = 8;
    u32 FroxelSlices = 64;
    f32 TemporalBlend = 0.85f;
    bool SpotBeamsEnabled = false;
    u32 BeamMaxLights = 8;
    u32 BeamSteps = 24;
    render::SpotBeamMethod BeamMethod = render::SpotBeamMethod::Analytic;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    void ApplyTo(render::RenderVolumetricSettings& Settings) const;
};

struct CubeLutStrip {
    u32 Size = 0;
    std::vector<u8> StripRgba8;
};
[[nodiscard]] core::Result<CubeLutStrip> ParseCubeLutToStrip(std::string_view CubeText);

class RenderLookLutCache {
public:
    void Resolve(
        const platform::VirtualFileSystem& Vfs,
        const PostProcessComponent& Params,
        u64 HotReloadCount,
        render::RenderColorGradingSettings& OutGrading
    );

    [[nodiscard]] core::Json Inspect() const;

private:
    core::ColorLutPath LoadedPath;
    u64 LoadedHotReloadCount = 0;
    u64 LutRevision = 0;
    u32 LutSize = 0;
    std::shared_ptr<const std::vector<u8>> Strip;
    std::string LastError;
};

}  // namespace plana::render_extract
