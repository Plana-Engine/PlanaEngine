#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/render/RenderSettings.h"
#include "plana/runtime/RenderLookTuningForward.h"
#include "plana/world/ProfileTuningStore.h"
#include "plana/world/TuningStore.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::runtime {

// Render quality tiers a person picks in the "render" domain (RenderTuningParams::Quality); each names a profile of
// the "render_quality" domain (RenderQualityTuningParams) with the same spelling.
enum class RenderQuality : u8 {
    Low,
    Medium,
    High,
    Ultra,
};

// What one render quality tier spends ("render_quality" tuning domain, `content/config/render_quality.json`): every
// render setting that trades frame time or memory for image quality. High is the code's default profile; Low, Medium
// and Ultra live only in the file and set every field (test "Every render quality tier sets every budget"), so a new
// render feature that costs frame time adds its field here and a value for each tier there.
struct RenderQualityTuningParams {
    // Sun cascaded shadow map size in texels per cascade (512..8192).
    i32 SunShadowMapResolution = 2048;

    // Local light shadows: at most this many CastShadows spot or point lights get tiles (0..8), in a square depth
    // atlas (a point light takes six tiles).
    i32 LocalShadowMaxLights = 8;
    i32 LocalShadowAtlasResolution = 2048;

    // Screen-space reflections of Lit PBR surfaces (render::RenderScreenReflectionSettings documents each value).
    // They run only with RenderTuningParams::AntiAliasing = Taa.
    render::ScreenReflectionQuality ScreenReflectionQuality = render::ScreenReflectionQuality::Off;

    // Decals drawn per frame, the nearest to the camera first (0..4096).
    i32 MaxDecals = 256;

    // Distance multiplier for automatic mesh LOD selection (> 1 keeps finer LODs further out).
    f32 MeshLodBias = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "render_quality";
    }

    // Fills the tier's fields of the frame's post-process settings.
    void ApplyTo(render::RenderPostProcessSettings& Settings) const;
};

struct RenderQualityTuningTraits {
    using Params = RenderQualityTuningParams;
    static constexpr world::ProfileTuningPolicy Policy{
        .ResetFallbackOnLoad = true,
        .DefaultProfile = "High"_id,
    };
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return Params::DomainKey();
    }
    [[nodiscard]] static core::Result<void> Validate(const Params& /*Candidate*/) {
        return {};
    }
};

// The "render_quality" profile of a tier: profiles are named after the RenderQuality enumerators.
[[nodiscard]] inline core::StringId RenderQualityProfileName(RenderQuality Quality) {
    return core::StringId::FromText(core::EnumName(Quality));
}

// Engine-wide render settings every scene shares ("render" tuning domain, `content/config/render.json`): tone
// mapping, anti-aliasing, auto exposure, culling, the quality tier, mesh LOD overrides and the viewport debug views.
// The scene's look lives in the profiles it picks through world::EnvironmentComponent ("post_process", "toon",
// "environment"); the camera's own exposure and lens are components on the camera entity. RenderSync copies all of
// them into render::RenderScene each frame.
struct RenderTuningParams {
    render::ToneMapOperator ToneMapper = render::ToneMapOperator::Neutral;
    render::AntiAliasingMode AntiAliasing = render::AntiAliasingMode::Fxaa;

    // Auto exposure meters the frame and moves it toward mid gray, within [Min, Max] stops around the camera's EV100
    // plus the post_process profile's ExposureCompensationEv.
    bool AutoExposureEnabled = true;
    f32 AutoExposureMinCompensationEv = -2.737f;
    f32 AutoExposureMaxCompensationEv = 2.0f;
    f32 ExposureAdaptationSpeed = 3.0f;

    bool GpuCullingEnabled = true;
    bool OcclusionCullingEnabled = true;

    // The "render_quality" profile this frame uses.
    RenderQuality Quality = RenderQuality::High;

    i32 ForceMeshLod = -1;

    // How screen-space reflections look (render::RenderScreenReflectionSettings documents each value); how much they
    // cost is RenderQualityTuningParams::ScreenReflectionQuality.
    f32 ScreenReflectionMaxRoughness = 0.5f;
    f32 ScreenReflectionMaxDistanceM = 30.0f;
    f32 ScreenReflectionThicknessM = 0.15f;

    // Viewport debug views (DevTools View menu, agent render_capture).
    render::VisualizationMode VisualizationMode = render::VisualizationMode::Lit;
    bool DrawWorldOriginAxes = false;
    bool DrawPhysicsColliders = false;
    bool DrawPhysicsContacts = false;
    bool DrawPhysicsVelocities = false;
    bool DrawPhysicsConstraints = false;
    bool DrawHumanoidSkeleton = false;
    bool DrawLocomotionDebug = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "render";
    }

    // Fills the engine-wide fields of the frame's post-process settings (not the profile ones: ApplyTo of
    // PostProcessTuningParams).
    void ApplyTo(render::RenderPostProcessSettings& Settings) const;
};

// Declarative subculture (NPR / PBR hybrid) character shading look profile ("toon" tuning domain,
// `content/config/toon.json`). Scenes pick a profile through
// world::EnvironmentComponent::ToonProfile; edits hot-reload with zero restart.
struct ToonTuningParams {
    // Multi-layer Ramp LUT rows (baked by the renderer into one atlas row per material part role). The look file
    // lists them flat under keys derived from the member path: RampSkin.DeepShadowThreshold is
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

    // Shading values (and their defaults) shared with render::RenderToonSettings. The look file lists them flat,
    // next to the ramp fields: Shading.AmbientScale is "shading_ambient_scale".
    render::ToonShadingParams Shading{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
    [[nodiscard]] static core::Result<void> Validate(const ToonTuningParams& Params);
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "toon";
    }

    // Revision feeds RenderToonSettings::RampRevision so the renderer re-bakes the ramp atlas.
    [[nodiscard]] render::RenderToonSettings ToRenderSettings(u64 Revision) const;
};

// Declarative cinematic post-processing look profile ("post_process" tuning domain,
// `content/config/post_process.json`): Bokeh DoF, motion blur, Mip-chain bloom, color grading, screen-space
// AO. Scenes pick a profile through world::EnvironmentComponent::PostProcessProfile.
struct PostProcessTuningParams {
    // The one exposure compensation, in stops on top of the camera's EV100 (positive = brighter). Auto exposure
    // (RenderTuningParams) pulls every scene's average to mid gray; a bright outdoor scene raises this to look like
    // daylight.
    f32 ExposureCompensationEv = 0.0f;

    // Bokeh depth of field is on while the active camera has a world::DepthOfFieldComponent, which also holds the lens
    // (focus distance / target, aperture, sensor); the profile sets only how far it may blur.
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
    f32 ShadowMidPivot = 0.25f;
    f32 MidHighlightPivot = 0.65f;
    f32 Saturation = 1.0f;
    f32 Contrast = 1.0f;
    // Optional Adobe `.cube` 3D LUT (logical content path, e.g. "engine://config/luts/anime_warm.cube").
    std::string LutPath;
    f32 LutStrength = 1.0f;

    // Screen-space ambient occlusion (GTAO; render::RenderAmbientOcclusionSettings documents each value).
    bool AoEnabled = false;
    f32 AoRadiusM = 0.75f;
    f32 AoFalloffRange = 0.6f;
    f32 AoPower = 1.6f;
    u32 AoSliceCount = 2;
    u32 AoStepsPerSlice = 4;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
    [[nodiscard]] static core::Result<void> Validate(const PostProcessTuningParams& Params);
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "post_process";
    }

    // Fills exposure / DoF / bloom / grading settings; the LUT strip itself is resolved by RenderLookLutCache.
    void ApplyTo(render::RenderPostProcessSettings& Settings) const;
};

// Volumetric fog / light scattering profile ("environment" tuning domain,
// `content/config/environment.json`). Scenes pick a profile through
// world::EnvironmentComponent::FogProfile. Later atmosphere / time-of-day settings extend this domain.
struct EnvironmentTuningParams {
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
    [[nodiscard]] static core::Result<void> Validate(const EnvironmentTuningParams& Params);
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "environment";
    }

    void ApplyTo(render::RenderVolumetricSettings& Settings) const;
};

// Traits binding a look parameter struct (ToonTuningParams / PostProcessTuningParams) to the shared
// world::ProfileTuningStore. Look files may omit fields and profiles: missing fields fall back to
// the struct defaults on every load.
template <typename ParamsType>
struct ProfiledLookTraits {
    using Params = ParamsType;
    static constexpr world::ProfileTuningPolicy Policy{
        .StrictSchemaVersion = false,
        .RequireProfileOnLoad = false,
        .ResetFallbackOnLoad = true,
    };
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return ParamsType::DomainKey();
    }
    [[nodiscard]] static core::Result<void> Validate(const Params& Candidate) {
        return ParamsType::Validate(Candidate);
    }
};

// RenderTuningStore, ToonTuningStore, PostProcessTuningStore and EnvironmentTuningStore are declared in
// RenderLookTuningForward.h.

// Parses an Adobe / Resolve `.cube` 3D LUT (LUT_3D_SIZE 2..64, optional DOMAIN_MIN/MAX) into an
// unwrapped RGBA8 strip: Size slices along +X, each Size x Size (R along X, G along Y, B = slice). Text that is no
// such LUT is InvalidData.
struct CubeLutStrip {
    u32 Size = 0;
    std::vector<u8> StripRgba8;
};
[[nodiscard]] core::Result<CubeLutStrip> ParseCubeLutToStrip(std::string_view CubeText);

// Resolves PostProcessTuningParams::LutPath into a shared LUT strip, re-reading the `.cube` file
// whenever the path or the owning tuning revision changes (zero-restart LUT hot reload).
class RenderLookLutCache {
public:
    void Resolve(
        const platform::VirtualFileSystem& Vfs,
        const PostProcessTuningParams& Params,
        u64 TuningRevision,
        render::RenderColorGradingSettings& OutGrading
    );

    [[nodiscard]] core::Json Inspect() const;

private:
    std::string LoadedPath;
    u64 LoadedTuningRevision = 0;
    u64 LutRevision = 0;
    u32 LutSize = 0;
    std::shared_ptr<const std::vector<u8>> Strip;
    std::string LastError;
};

}  // namespace plana::runtime
