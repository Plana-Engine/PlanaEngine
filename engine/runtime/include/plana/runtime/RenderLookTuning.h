#pragma once

#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/render/CameraView.h"
#include "plana/world/ProfileTuningStore.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::runtime {

// Declarative subculture (NPR / PBR hybrid) character shading look profile ("toon" tuning domain,
// `content/config/character_toon.toon.json`). Scenes pick a profile through
// world::EnvironmentComponent::ToonProfile; edits hot-reload with zero restart.
struct ToonLookParams {
    // Multi-layer Ramp LUT rows (baked by the renderer into one atlas row per material part role).
    f32 RampDefaultShadowThreshold = 0.50f;
    f32 RampDefaultShadowSoftness = 0.045f;
    f32 RampDefaultDeepThreshold = 0.18f;
    f32 RampDefaultDeepSoftness = 0.10f;
    core::Vec3 RampDefaultShadowTint{0.60f, 0.58f, 0.72f};
    core::Vec3 RampDefaultDeepTint{0.40f, 0.38f, 0.55f};

    f32 RampSkinShadowThreshold = 0.50f;
    f32 RampSkinShadowSoftness = 0.035f;
    f32 RampSkinDeepThreshold = 0.14f;
    f32 RampSkinDeepSoftness = 0.10f;
    core::Vec3 RampSkinShadowTint{0.88f, 0.66f, 0.66f};
    core::Vec3 RampSkinDeepTint{0.70f, 0.50f, 0.56f};

    f32 RampHairShadowThreshold = 0.48f;
    f32 RampHairShadowSoftness = 0.06f;
    f32 RampHairDeepThreshold = 0.16f;
    f32 RampHairDeepSoftness = 0.12f;
    core::Vec3 RampHairShadowTint{0.62f, 0.56f, 0.70f};
    core::Vec3 RampHairDeepTint{0.42f, 0.38f, 0.54f};

    // Shading values (and their defaults) shared with render::RenderToonSettings. The look file lists them flat,
    // next to the ramp fields ("AmbientScale", not "Shading.AmbientScale").
    render::ToonShadingParams Shading{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
    [[nodiscard]] static bool Validate(const ToonLookParams& Params, std::string& OutError);
    [[nodiscard]] static const char* DomainLabel() noexcept {
        return "character_toon";
    }

    // Revision feeds RenderToonSettings::RampRevision so the renderer re-bakes the ramp atlas.
    [[nodiscard]] render::RenderToonSettings ToRenderSettings(u64 Revision) const;
};

// Declarative cinematic post-processing look profile ("postprocess" tuning domain,
// `content/config/post_process.postprocess.json`): Bokeh DoF, Mip-chain bloom, color grading.
// Scenes pick a profile through world::EnvironmentComponent::PostProcessProfile.
struct PostProcessLookParams {
    // Lens state (focus distance / target, aperture, sensor) lives on world::CameraComponent.
    bool DofEnabled = false;
    f32 DofMaxCocRadiusPixels = 14.0f;

    bool BloomEnabled = false;
    f32 BloomThreshold = 1.0f;
    f32 BloomSoftKnee = 0.5f;
    f32 BloomIntensity = 0.06f;
    f32 BloomScatter = 0.7f;
    u32 BloomMipCount = 5;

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

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
    [[nodiscard]] static bool Validate(const PostProcessLookParams& Params, std::string& OutError);
    [[nodiscard]] static const char* DomainLabel() noexcept {
        return "post_process";
    }

    // Fills DoF / bloom / grading settings; the LUT strip itself is resolved by RenderLookLutCache.
    void ApplyTo(render::RenderPostProcessSettings& Settings) const;
};

// Volumetric fog / light scattering profile ("environment" tuning domain,
// `content/config/atmosphere.environment.json`). Scenes pick a profile through
// world::EnvironmentComponent::FogProfile. Later atmosphere / time-of-day settings extend this domain.
struct EnvironmentLookParams {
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
    bool SpotBeamRaymarch = false;
    u32 BeamMaxLights = 8;
    u32 BeamSteps = 24;
    render::SpotBeamMethod BeamMethod = render::SpotBeamMethod::Analytic;
    bool StableFroxels = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
    [[nodiscard]] static bool Validate(const EnvironmentLookParams& Params, std::string& OutError);
    [[nodiscard]] static const char* DomainLabel() noexcept {
        return "environment";
    }

    void ApplyTo(render::RenderVolumetricSettings& Settings) const;
};

// Traits binding a look parameter struct (ToonLookParams / PostProcessLookParams) to the shared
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
        return ParamsType::DomainLabel();
    }
    static void BuildDefaults(
        std::string& OutDefaultProfileName,
        std::unordered_map<std::string, Params>& OutProfiles
    ) {
        OutDefaultProfileName = "default";
        OutProfiles.emplace("default", Params{});
    }
    [[nodiscard]] static bool Validate(const Params& Candidate, std::string& OutError) {
        return ParamsType::Validate(Candidate, OutError);
    }
};

template <typename ParamsType>
using ProfiledLookStore = world::ProfileTuningStore<ProfiledLookTraits<ParamsType>>;

using ToonLookStore = ProfiledLookStore<ToonLookParams>;
using PostProcessLookStore = ProfiledLookStore<PostProcessLookParams>;
using EnvironmentLookStore = ProfiledLookStore<EnvironmentLookParams>;

// Parses an Adobe / Resolve `.cube` 3D LUT (LUT_3D_SIZE 2..64, optional DOMAIN_MIN/MAX) into an
// unwrapped RGBA8 strip: Size slices along +X, each Size x Size (R along X, G along Y, B = slice).
[[nodiscard]] bool ParseCubeLutToStrip(
    std::string_view CubeText,
    u32& OutSize,
    std::vector<u8>& OutStripRgba8,
    std::string& OutError
);

// Resolves PostProcessLookParams::LutPath into a shared LUT strip, re-reading the `.cube` file
// whenever the path or the owning tuning revision changes (zero-restart LUT hot reload).
class RenderLookLutCache {
public:
    void Resolve(
        const platform::VirtualFileSystem& Vfs,
        const PostProcessLookParams& Params,
        u64 TuningRevision,
        render::RenderColorGradingSettings& OutGrading
    );

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    std::string LoadedPath;
    u64 LoadedTuningRevision = 0;
    u64 LutRevision = 0;
    u32 LutSize = 0;
    std::shared_ptr<const std::vector<u8>> Strip;
    std::string LastError;
};

}  // namespace plana::runtime
