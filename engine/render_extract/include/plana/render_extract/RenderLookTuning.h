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

// Engine-wide render settings every scene shares (tuning resource "render", `content/config/render.json`): tone
// mapping, anti-aliasing, auto exposure, culling, what the frame spends on shadows, reflections, decals and mesh LOD,
// and the viewport debug views.
// The scene's toon look and fog are the ToonComponent and FogComponent on its environment entity; the camera's own
// exposure, lens and post-processing are components on the camera entity. render_extract.extract copies all of them
// into render::RenderScene each frame.
struct RenderTuningParams {
    static constexpr std::string_view TuningName = "render";

    render::ToneMapOperator ToneMapper = render::ToneMapOperator::Neutral;
    render::AntiAliasingMode AntiAliasing = render::AntiAliasingMode::Taa;

    // Auto exposure meters the frame and moves it toward mid gray, within the active camera's PostProcessComponent
    // range around the camera's EV100 plus its ExposureCompensationEv.
    bool AutoExposureEnabled = true;
    f32 ExposureAdaptationSpeed = 3.0f;

    bool GpuCullingEnabled = true;
    bool OcclusionCullingEnabled = true;

    // Sun cascaded shadow map size in texels per cascade (512..8192).
    i32 SunShadowMapResolution = 2048;
    // Local light shadows: at most this many CastShadows spot or point lights get tiles (0..8), in a square depth
    // atlas (a point light takes six tiles).
    i32 LocalShadowMaxLights = 8;
    i32 LocalShadowAtlasResolution = 2048;
    // Decals drawn per frame, the nearest to the camera first (0..4096).
    i32 MaxDecals = 256;
    // Distance multiplier for automatic mesh LOD selection (> 1 keeps finer LODs further out).
    f32 MeshLodDistanceScale = 1.0f;
    i32 ForceMeshLod = -1;

    // Screen-space reflections of Lit PBR surfaces (render::RenderScreenReflectionSettings documents each value); they
    // run only with AntiAliasing = Taa.
    render::ScreenReflectionQuality ScreenReflectionQuality = render::ScreenReflectionQuality::Off;
    f32 ScreenReflectionMaxRoughness = 0.5f;
    f32 ScreenReflectionMaxDistanceM = 30.0f;
    f32 ScreenReflectionThicknessM = 0.15f;

    // Realtime probe GI (render::RenderGiSettings documents each value).
    bool GiEnabled = true;
    i32 GiProbesPerFrame = 2048;

    // Viewport debug view (DevTools View menu, agent render_capture); debug lines are world::DebugDrawParams.
    render::VisualizationMode VisualizationMode = render::VisualizationMode::Lit;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    // Fills the engine-wide fields of the frame's post-process settings (not the camera's ones: ApplyTo of
    // PostProcessComponent).
    void ApplyTo(render::RenderPostProcessSettings& Settings) const;
};

// Declarative subculture (NPR / PBR hybrid) character shading look of a scene: a component on its environment entity
// (the one with world::EnvironmentComponent). No component = these defaults.
struct ToonComponent {
    // Multi-layer Ramp LUT rows (baked by the renderer into one atlas row per material part role). Scene files list
    // them flat under keys derived from the member path: RampSkin.DeepShadowThreshold is
    // "ramp_skin_deep_shadow_threshold" (core::JsonKeyFromCppName).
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

    // Shading values (and their defaults) shared with render::RenderToonSettings, listed flat next to the ramp
    // fields: Shading.AmbientScale is "shading_ambient_scale". The indirect value ratios keep to either side of 1
    // (field ranges), so the maximum is never below the minimum.
    render::ToonShadingParams Shading{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    [[nodiscard]] render::RenderToonSettings ToRenderSettings() const;
};

// Cinematic post-processing of a camera: exposure range, Bokeh DoF, motion blur, Mip-chain bloom, color grading,
// screen-space AO, vignette and film grain. A component on the camera entity; the active camera's is drawn (none =
// these defaults).
struct PostProcessComponent {
    // The one exposure compensation, in stops on top of the camera's EV100 (positive = brighter). Auto exposure
    // (RenderTuningParams) pulls every scene's average to mid gray; a bright outdoor camera raises this to look like
    // daylight.
    f32 ExposureCompensationEv = 0.0f;
    // How far auto exposure may move from the camera's EV100, in stops. A dark interior keeps its darkness when the
    // camera's EV100 fits the room and Max is near 0, so metering cannot brighten it to mid gray. The field ranges
    // keep Min at or below 0 and Max at or above it.
    // log2(0.15): auto exposure never darkens below 0.15x the camera exposure.
    f32 AutoExposureMinCompensationEv = -2.737f;
    f32 AutoExposureMaxCompensationEv = 2.0f;

    // Bokeh depth of field is on while the active camera has a world::DepthOfFieldComponent, which also holds the lens
    // (focus distance / target, aperture, sensor); this sets only how far it may blur.
    f32 DofMaxCocRadiusPixels = 14.0f;

    // Camera and object motion blur (render::RenderMotionBlurSettings documents each value).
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
    // The shadow / midtone pivot stays below 0.5 and the midtone / highlight pivot at or above it (field ranges), so
    // they never cross.
    f32 ShadowMidPivot = 0.25f;
    f32 MidHighlightPivot = 0.65f;
    f32 Saturation = 1.0f;
    f32 Contrast = 1.0f;
    // Optional Adobe `.cube` 3D LUT (logical content path, e.g. "engine://config/luts/anime_warm.cube").
    core::ColorLutPath LutPath;
    f32 LutStrength = 1.0f;

    // Screen-space ambient occlusion (GTAO; render::RenderAmbientOcclusionSettings documents each value).
    bool AoEnabled = false;
    f32 AoRadiusM = 0.75f;
    f32 AoFalloffRange = 0.6f;
    f32 AoPower = 1.6f;
    u32 AoSliceCount = 2;
    u32 AoStepsPerSlice = 4;

    // Vignette and film grain (render::RenderScreenEffectSettings documents each value); 0 strength = off.
    f32 VignetteStrength = 0.0f;
    f32 VignetteStartFraction = 0.4f;
    f32 FilmGrainStrength = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    // Fills exposure / DoF / bloom / grading settings; the LUT strip itself is resolved by RenderLookLutCache.
    void ApplyTo(render::RenderPostProcessSettings& Settings) const;
};

// Volumetric fog / light scattering of a scene: a component on its environment entity (the one with
// world::EnvironmentComponent). No component = no fog.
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

// Parses an Adobe / Resolve `.cube` 3D LUT (LUT_3D_SIZE 2..64, optional DOMAIN_MIN/MAX) into an
// unwrapped RGBA8 strip: Size slices along +X, each Size x Size (R along X, G along Y, B = slice). Text that is no
// such LUT is InvalidData.
struct CubeLutStrip {
    u32 Size = 0;
    std::vector<u8> StripRgba8;
};
[[nodiscard]] core::Result<CubeLutStrip> ParseCubeLutToStrip(std::string_view CubeText);

// Resolves PostProcessComponent::LutPath into a shared LUT strip, re-reading the `.cube` file whenever the path or
// the runtime's hot reload count (RuntimeStats::HotReloadEventsApplied) changes (zero-restart LUT hot reload).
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
