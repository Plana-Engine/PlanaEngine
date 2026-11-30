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

    f32 DirectLightScale = 1.0f;
    f32 AmbientScale = 0.75f;
    f32 IblFlatten = 0.75f;
    f32 MinShadowLight = 0.0f;

    core::Vec3 SssTint{1.0f, 0.42f, 0.30f};
    f32 SssStrength = 0.22f;

    bool RimEnabled = true;
    core::Vec3 RimColor{1.0f, 0.97f, 0.92f};
    f32 RimStrength = 0.55f;
    f32 RimWidthPixels = 3.5f;
    f32 RimDepthThresholdM = 0.06f;
    f32 RimShadowSideScale = 0.35f;

    f32 FaceSdfSoftness = 0.04f;
    f32 FaceSphericalNormalBlend = 0.80f;
    f32 FaceCenterHeightM = 0.085f;
    f32 FaceRadiusM = 0.13f;
    bool HairShadowEnabled = true;
    f32 HairShadowOffsetPixels = 7.0f;
    f32 HairShadowStrength = 0.55f;
    f32 HairShadowMaxDepthM = 0.12f;

    f32 HairSpecularStrength = 0.20f;
    f32 HairSpecularExponent = 220.0f;
    f32 HairSpecularShift = 0.12f;
    f32 HairSecondaryStrength = 0.06f;
    f32 HairSecondaryExponent = 40.0f;
    f32 HairSecondaryShift = -0.18f;

    f32 EyeParallaxDepth = 0.012f;
    f32 EyeHighlightStrength = 1.4f;
    f32 EyeHighlightExponent = 180.0f;
    bool SeeThroughEnabled = true;
    f32 SeeThroughOpacity = 0.55f;

    f32 SpecularStrength = 0.85f;
    f32 MatCapStrength = 0.65f;

    bool OutlineEnabled = true;
    f32 OutlineWidthPixels = 1.6f;
    f32 OutlineMaxWidthM = 0.004f;
    f32 OutlineFadeStartM = 14.0f;
    f32 OutlineFadeEndM = 38.0f;
    f32 OutlineDepthBias = 0.0006f;
    core::Vec3 OutlineDarkTint{0.28f, 0.22f, 0.26f};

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
    // Optional Adobe `.cube` 3D LUT (logical content path, e.g. "config/luts/anime_warm.cube").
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

// Named-profile tuning store (same contract as CameraTuningStore) shared by the Toon and
// PostProcess look domains. Instantiated for ToonLookParams and PostProcessLookParams only.
template <typename ParamsType>
class ProfiledLookStore {
public:
    ProfiledLookStore();

    void ResetDefaults();

    [[nodiscard]] const ParamsType& GetProfile(std::string_view ProfileName) const;
    [[nodiscard]] bool HasProfile(std::string_view ProfileName) const;
    [[nodiscard]] const std::string& GetDefaultProfileName() const noexcept {
        return DefaultProfileName;
    }
    void SetProfile(std::string ProfileName, const ParamsType& Params);

    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

    [[nodiscard]] nlohmann::json ToJson() const;
    [[nodiscard]] bool LoadFromJson(const nlohmann::json& RootJson, std::string& OutError);
    [[nodiscard]] bool PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError);
    [[nodiscard]] bool LoadFromFile(
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    );
    [[nodiscard]] bool SaveToFile(
        platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    ) const;
    [[nodiscard]] nlohmann::json Inspect() const;

private:
    std::string DefaultProfileName = "default";
    std::unordered_map<std::string, ParamsType> Profiles;
    ParamsType FallbackProfile{};
    u64 Revision = 1;
};

using ToonLookStore = ProfiledLookStore<ToonLookParams>;
using PostProcessLookStore = ProfiledLookStore<PostProcessLookParams>;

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
