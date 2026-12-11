#include "plana/runtime/RenderLookTuning.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>

#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/ProfileTuningStoreImpl.h"
#include "plana/world/TuningStoreImpl.h"

namespace plana::runtime {

namespace {

[[nodiscard]] std::string_view TrimAscii(std::string_view Text) noexcept {
    const auto IsSpace = [](char Ch) {
        return Ch == ' ' || Ch == '\t' || Ch == '\r' || Ch == '\n';
    };
    while (!Text.empty() && IsSpace(Text.front())) {
        Text.remove_prefix(1);
    }
    while (!Text.empty() && IsSpace(Text.back())) {
        Text.remove_suffix(1);
    }
    return Text;
}

// Splits whitespace-separated tokens and parses up to MaxCount floats; returns the parsed count.
[[nodiscard]] usize ParseFloats(std::string_view Line, f32* OutValues, usize MaxCount) noexcept {
    usize Count = 0;
    usize Cursor = 0;
    while (Cursor < Line.size() && Count < MaxCount) {
        while (Cursor < Line.size() && (Line[Cursor] == ' ' || Line[Cursor] == '\t')) {
            ++Cursor;
        }
        usize End = Cursor;
        while (End < Line.size() && Line[End] != ' ' && Line[End] != '\t') {
            ++End;
        }
        if (End == Cursor) {
            break;
        }
        f32 Parsed = 0.0f;
        const auto Result = std::from_chars(Line.data() + Cursor, Line.data() + End, Parsed);
        if (Result.ec != std::errc{} || Result.ptr != Line.data() + End || !std::isfinite(Parsed)) {
            return 0u;
        }
        OutValues[Count++] = Parsed;
        Cursor = End;
    }
    return Count;
}

}  // namespace

// ------------------------------------------------------------------------------------------------
// ToonTuningParams
// ------------------------------------------------------------------------------------------------

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
const core::TypeDescriptor& RenderTuningParams::DescribeType() {
    using Self = RenderTuningParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "RenderTuningParams",
            "Engine-wide render settings: tone mapping, anti-aliasing, auto exposure, culling, mesh LOD, local shadow "
            "budget, screen-space reflections and viewport debug views."
        )
            .EnumField(
                "ToneMapper",
                &Self::ToneMapper,
                core::FieldFlags::Default,
                "HDR tone mapping operator (Aces, Agx, AgxPunchy, Neutral, Gt, Gt7, TonyMcMapface)"
            )
            .EnumField(
                "AntiAliasing",
                &Self::AntiAliasing,
                core::FieldFlags::Default,
                "Post-process anti-aliasing mode (None, Fxaa, Taa)"
            )
            .Field(
                "AutoExposureEnabled",
                &Self::AutoExposureEnabled,
                core::FieldFlags::Default,
                "Enable GPU luminance histogram auto-exposure"
            )
            .Field(
                "AutoExposureMinCompensationEv",
                &Self::AutoExposureMinCompensationEv,
                core::FieldFlags::Default,
                "Lowest auto-exposure adjustment in stops relative to the camera's EV100 (darkest)"
            )
            .Field(
                "AutoExposureMaxCompensationEv",
                &Self::AutoExposureMaxCompensationEv,
                core::FieldFlags::Default,
                "Highest auto-exposure adjustment in stops relative to the camera's EV100 (brightest)"
            )
            .Field(
                "ExposureAdaptationSpeed",
                &Self::ExposureAdaptationSpeed,
                core::FieldFlags::Default,
                "Temporal auto-exposure adaptation rate"
            )
            .AtLeast(0.1)
            .Field(
                "GpuCullingEnabled",
                &Self::GpuCullingEnabled,
                core::FieldFlags::Default,
                "Enable GPU compute frustum culling before indirect draw"
            )
            .Field(
                "OcclusionCullingEnabled",
                &Self::OcclusionCullingEnabled,
                core::FieldFlags::Default,
                "Skip main view objects hidden behind nearer geometry (two-phase depth pyramid test; needs GPU culling "
                "and adds a depth prepass)"
            )
            .EnumField(
                "Quality",
                &Self::Quality,
                core::FieldFlags::Default,
                "Render quality tier: the render_quality profile (Low, Medium, High, Ultra) whose shadow, reflection "
                "and mesh LOD budgets this frame uses"
            )
            .Field(
                "ForceMeshLod",
                &Self::ForceMeshLod,
                core::FieldFlags::Default,
                "Force mesh LOD level [0..3], or -1 for automatic distance selection"
            )
            .Field(
                "ScreenReflectionMaxRoughness",
                &Self::ScreenReflectionMaxRoughness,
                core::FieldFlags::Default,
                "Surfaces rougher than this keep only probe / IBL reflections (the last quarter fades out)"
            )
            .Range(0.0, 1.0)
            .Field(
                "ScreenReflectionMaxDistanceM",
                &Self::ScreenReflectionMaxDistanceM,
                core::FieldFlags::Default,
                "Longest screen-space reflection ray in meters"
            )
            .Range(0.5, 500.0)
            .Field(
                "ScreenReflectionThicknessM",
                &Self::ScreenReflectionThicknessM,
                core::FieldFlags::Default,
                "Assumed thickness of surfaces a reflection ray passes behind, in meters at 1 m view depth"
            )
            .Range(0.01, 2.0)
            .EnumField(
                "VisualizationMode",
                &Self::VisualizationMode,
                core::FieldFlags::Default,
                "What the viewport shows. Lit: final image. CsmCascades: lit, tinted per sun shadow cascade. "
                "LightingOnly: lighting on gray surfaces without normal maps; DetailLighting: the same with normal "
                "maps. "
                "Raw data modes (no exposure, bloom, depth of field, fog or color grading): Unlit (base color + "
                "emissive); BaseColor; WorldNormal; OrmMaterial (r=AO, g=roughness, b=metallic); Roughness; Metallic; "
                "ShadingModel (gray Lit PBR, orange Toon, cyan Unlit); ScreenOcclusion (r=AO, g=contact shadow); "
                "ToonRamp (Toon ramp coordinate after face SDF and shadows, black = not Toon); ToonShadow (black = "
                "cast shadow, red = bangs shadow); ToonFaceSdf (gray = face SDF light, blue = spherical fallback "
                "without an SDF texture); PartRole (peach Face, coral Skin, purple Hair, cyan Eye, yellow Brow, green "
                "Cloth, blue Metal, gray None, near-black not Toon); Wireframe (triangle edges over dark surfaces); "
                "MeshLod (white LOD0, green LOD1, yellow LOD2, red LOD3); SceneDepth (view distance, log scale: "
                "white near, black at 1 km); MotionVectors (screen motion since last frame, hue = direction); "
                "LightComplexity (local lights in the pixel's cluster: black 0, blue 1, green 2-3, yellow 4-7, red "
                "8+); ScreenReflections (screen-space reflection color times its confidence, black = probes / IBL "
                "only)"
            )
            .Field(
                "DrawWorldOriginAxes",
                &Self::DrawWorldOriginAxes,
                core::FieldFlags::Default,
                "Automatically emit debug RGB axes at world origin (0,0,0)"
            )
            .Field(
                "DrawPhysicsColliders",
                &Self::DrawPhysicsColliders,
                core::FieldFlags::Default,
                "Emit Jolt collider wireframe debug lines"
            )
            .Field(
                "DrawPhysicsContacts",
                &Self::DrawPhysicsContacts,
                core::FieldFlags::Default,
                "Emit Jolt collision contact points and normals"
            )
            .Field(
                "DrawPhysicsVelocities",
                &Self::DrawPhysicsVelocities,
                core::FieldFlags::Default,
                "Emit linear velocity vectors for dynamic bodies and characters"
            )
            .Field(
                "DrawPhysicsConstraints",
                &Self::DrawPhysicsConstraints,
                core::FieldFlags::Default,
                "Emit physics constraint debug wireframes"
            )
            .Field(
                "DrawHumanoidSkeleton",
                &Self::DrawHumanoidSkeleton,
                core::FieldFlags::Default,
                "Emit humanoid skeleton joints and bone sockets as debug wireframes"
            )
            .Field(
                "DrawLocomotionDebug",
                &Self::DrawLocomotionDebug,
                core::FieldFlags::Default,
                "Emit each character's move input, predicted and playing motion matching paths, body offset from the "
                "capsule, pinned feet and foot IK targets as debug lines"
            )
            .Build();
    return Descriptor;
}

void RenderTuningParams::ApplyTo(render::RenderPostProcessSettings& Settings) const {
    Settings.ToneMapper = ToneMapper;
    Settings.AntiAliasing = AntiAliasing;
    Settings.AutoExposureEnabled = AutoExposureEnabled;
    Settings.AutoExposureMinCompensationEv = AutoExposureMinCompensationEv;
    Settings.AutoExposureMaxCompensationEv = AutoExposureMaxCompensationEv;
    Settings.AdaptationSpeed = ExposureAdaptationSpeed;
    Settings.GpuCullingEnabled = GpuCullingEnabled;
    Settings.OcclusionCullingEnabled = OcclusionCullingEnabled;
    Settings.ScreenReflections.MaxRoughness = ScreenReflectionMaxRoughness;
    Settings.ScreenReflections.MaxDistanceM = ScreenReflectionMaxDistanceM;
    Settings.ScreenReflections.ThicknessM = ScreenReflectionThicknessM;
    Settings.VisualizationMode = static_cast<u32>(VisualizationMode);
}

const core::TypeDescriptor& RenderQualityTuningParams::DescribeType() {
    using Self = RenderQualityTuningParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "RenderQualityTuningParams",
            "What one render quality tier spends: sun and local shadows, screen-space reflections, decals and mesh "
            "LOD distances."
        )
            .Field(
                "SunShadowMapResolution",
                &Self::SunShadowMapResolution,
                core::FieldFlags::Default,
                "Sun cascaded shadow map size in texels per cascade (512..8192)"
            )
            .Range(512.0, 8192.0)
            .Field(
                "LocalShadowMaxLights",
                &Self::LocalShadowMaxLights,
                core::FieldFlags::Default,
                "Most CastShadows spot or point lights that get shadow atlas tiles per frame (0..8)"
            )
            .Range(0.0, 8.0)
            .Field(
                "LocalShadowAtlasResolution",
                &Self::LocalShadowAtlasResolution,
                core::FieldFlags::Default,
                "Square local light shadow atlas size in texels (512..8192)"
            )
            .Range(512.0, 8192.0)
            .EnumField(
                "ScreenReflectionQuality",
                &Self::ScreenReflectionQuality,
                core::FieldFlags::Default,
                "Screen-space reflections of Lit PBR surfaces: Off, Low (half resolution, 16 steps), Medium (half "
                "resolution, 32 steps), High (full resolution, 48 steps). Runs only with anti_aliasing Taa; where a "
                "ray misses, reflection probes and the sky IBL stay"
            )
            .Field(
                "MaxDecals",
                &Self::MaxDecals,
                core::FieldFlags::Default,
                "Decals drawn per frame, the nearest to the camera first (0..4096)"
            )
            .Range(0.0, 4096.0)
            .Field(
                "MeshLodBias",
                &Self::MeshLodBias,
                core::FieldFlags::Default,
                "Distance multiplier for automatic mesh LOD0..LOD3 selection (> 1 keeps finer LODs further out)"
            )
            .Range(0.1, 10.0)
            .Build();
    return Descriptor;
}

void RenderQualityTuningParams::ApplyTo(render::RenderPostProcessSettings& Settings) const {
    Settings.ScreenReflections.Quality = ScreenReflectionQuality;
}

const core::TypeDescriptor& ToonTuningParams::DescribeType() {
    using Self = ToonTuningParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "ToonTuningParams",
            "Subculture NPR/PBR hybrid character shading look (ramp LUT, SSS, rim, face, hair, eye, outline)."
        )
            .Field("RampDefault.ShadowThreshold", &Self::RampDefault, &render::RenderToonRampRow::ShadowThreshold)
            .Range(0.0, 1.0)
            .Field("RampDefault.ShadowSoftness", &Self::RampDefault, &render::RenderToonRampRow::ShadowSoftness)
            .Range(0.0, 1.0)
            .Field(
                "RampDefault.DeepShadowThreshold",
                &Self::RampDefault,
                &render::RenderToonRampRow::DeepShadowThreshold
            )
            .Range(0.0, 1.0)
            .Field("RampDefault.DeepShadowSoftness", &Self::RampDefault, &render::RenderToonRampRow::DeepShadowSoftness)
            .Range(0.0, 1.0)
            .Field("RampDefault.ShadowTint", &Self::RampDefault, &render::RenderToonRampRow::ShadowTint)
            .Field("RampDefault.DeepShadowTint", &Self::RampDefault, &render::RenderToonRampRow::DeepShadowTint)
            .Field("RampSkin.ShadowThreshold", &Self::RampSkin, &render::RenderToonRampRow::ShadowThreshold)
            .Range(0.0, 1.0)
            .Field("RampSkin.ShadowSoftness", &Self::RampSkin, &render::RenderToonRampRow::ShadowSoftness)
            .Range(0.0, 1.0)
            .Field("RampSkin.DeepShadowThreshold", &Self::RampSkin, &render::RenderToonRampRow::DeepShadowThreshold)
            .Range(0.0, 1.0)
            .Field("RampSkin.DeepShadowSoftness", &Self::RampSkin, &render::RenderToonRampRow::DeepShadowSoftness)
            .Range(0.0, 1.0)
            .Field("RampSkin.ShadowTint", &Self::RampSkin, &render::RenderToonRampRow::ShadowTint)
            .Field("RampSkin.DeepShadowTint", &Self::RampSkin, &render::RenderToonRampRow::DeepShadowTint)
            .Field("RampHair.ShadowThreshold", &Self::RampHair, &render::RenderToonRampRow::ShadowThreshold)
            .Range(0.0, 1.0)
            .Field("RampHair.ShadowSoftness", &Self::RampHair, &render::RenderToonRampRow::ShadowSoftness)
            .Range(0.0, 1.0)
            .Field("RampHair.DeepShadowThreshold", &Self::RampHair, &render::RenderToonRampRow::DeepShadowThreshold)
            .Range(0.0, 1.0)
            .Field("RampHair.DeepShadowSoftness", &Self::RampHair, &render::RenderToonRampRow::DeepShadowSoftness)
            .Range(0.0, 1.0)
            .Field("RampHair.ShadowTint", &Self::RampHair, &render::RenderToonRampRow::ShadowTint)
            .Field("RampHair.DeepShadowTint", &Self::RampHair, &render::RenderToonRampRow::DeepShadowTint)
            .Field("Shading.DirectLightScale", &Self::Shading, &render::ToonShadingParams::DirectLightScale)
            .AtLeast(0.0)
            .Field("Shading.AmbientScale", &Self::Shading, &render::ToonShadingParams::AmbientScale)
            .AtLeast(0.0)
            .Field("Shading.IblFlatten", &Self::Shading, &render::ToonShadingParams::IblFlatten)
            .Range(0.0, 1.0)
            .Field("Shading.MinShadowLight", &Self::Shading, &render::ToonShadingParams::MinShadowLight)
            .AtLeast(0.0)
            .Field("Shading.LightMax", &Self::Shading, &render::ToonShadingParams::LightMax)
            .AtLeast(0.001)
            .Field("Shading.RimLightFacing", &Self::Shading, &render::ToonShadingParams::RimLightFacing)
            .Range(0.0, 1.0)
            .Field("Shading.IndirectCameraPull", &Self::Shading, &render::ToonShadingParams::IndirectCameraPull)
            .Range(0.0, 1.0)
            .Field("Shading.IndirectHeadSpherical", &Self::Shading, &render::ToonShadingParams::IndirectHeadSpherical)
            .Range(0.0, 1.0)
            .Field("Shading.IndirectMaxSaturation", &Self::Shading, &render::ToonShadingParams::IndirectMaxSaturation)
            .Range(0.0, 1.0)
            .Field("Shading.IndirectSkinSaturation", &Self::Shading, &render::ToonShadingParams::IndirectSkinSaturation)
            .Range(0.0, 1.0)
            .Field("Shading.IndirectMinValueRatio", &Self::Shading, &render::ToonShadingParams::IndirectMinValueRatio)
            .AtLeast(0.0)
            .Field("Shading.SelfShadowSkipM", &Self::Shading, &render::ToonShadingParams::SelfShadowSkipM)
            .Range(0.0, 4.0)
            .Field("Shading.IndirectMaxValueRatio", &Self::Shading, &render::ToonShadingParams::IndirectMaxValueRatio)
            .Field("Shading.SssTint", &Self::Shading, &render::ToonShadingParams::SssTint)
            .Field("Shading.SssStrength", &Self::Shading, &render::ToonShadingParams::SssStrength)
            .AtLeast(0.0)
            .Field("Shading.RimEnabled", &Self::Shading, &render::ToonShadingParams::RimEnabled)
            .Field("Shading.RimColor", &Self::Shading, &render::ToonShadingParams::RimColor)
            .Field("Shading.RimStrength", &Self::Shading, &render::ToonShadingParams::RimStrength)
            .AtLeast(0.0)
            .Field("Shading.RimWidthPixels", &Self::Shading, &render::ToonShadingParams::RimWidthPixels)
            .Range(0.0, 64.0)
            .Field("Shading.RimDepthThresholdM", &Self::Shading, &render::ToonShadingParams::RimDepthThresholdM)
            .AtLeast(0.001)
            .Field("Shading.RimShadowSideScale", &Self::Shading, &render::ToonShadingParams::RimShadowSideScale)
            .Range(0.0, 1.0)
            .Field("Shading.FaceSdfSoftness", &Self::Shading, &render::ToonShadingParams::FaceSdfSoftness)
            .Range(0.0, 1.0)
            .Field(
                "Shading.FaceSphericalNormalBlend",
                &Self::Shading,
                &render::ToonShadingParams::FaceSphericalNormalBlend
            )
            .Range(0.0, 1.0)
            .Field("Shading.FaceCenterHeightM", &Self::Shading, &render::ToonShadingParams::FaceCenterHeightM)
            .Field("Shading.FaceRadiusM", &Self::Shading, &render::ToonShadingParams::FaceRadiusM)
            .AtLeast(0.001)
            .Field("Shading.HairShadowEnabled", &Self::Shading, &render::ToonShadingParams::HairShadowEnabled)
            .Field("Shading.HairShadowOffsetPixels", &Self::Shading, &render::ToonShadingParams::HairShadowOffsetPixels)
            .Range(0.0, 64.0)
            .Field("Shading.HairShadowStrength", &Self::Shading, &render::ToonShadingParams::HairShadowStrength)
            .Range(0.0, 1.0)
            .Field("Shading.HairShadowMaxDepthM", &Self::Shading, &render::ToonShadingParams::HairShadowMaxDepthM)
            .AtLeast(0.001)
            .Field("Shading.HairSpecularStrength", &Self::Shading, &render::ToonShadingParams::HairSpecularStrength)
            .AtLeast(0.0)
            .Field("Shading.HairSpecularExponent", &Self::Shading, &render::ToonShadingParams::HairSpecularExponent)
            .AtLeast(1.0)
            .Field("Shading.HairSpecularShift", &Self::Shading, &render::ToonShadingParams::HairSpecularShift)
            .Field("Shading.HairSecondaryStrength", &Self::Shading, &render::ToonShadingParams::HairSecondaryStrength)
            .AtLeast(0.0)
            .Field("Shading.HairSecondaryExponent", &Self::Shading, &render::ToonShadingParams::HairSecondaryExponent)
            .AtLeast(1.0)
            .Field("Shading.HairSecondaryShift", &Self::Shading, &render::ToonShadingParams::HairSecondaryShift)
            .Field("Shading.EyeParallaxDepth", &Self::Shading, &render::ToonShadingParams::EyeParallaxDepth)
            .Range(-0.25, 0.25)
            .Field("Shading.EyeHighlightStrength", &Self::Shading, &render::ToonShadingParams::EyeHighlightStrength)
            .AtLeast(0.0)
            .Field("Shading.EyeHighlightExponent", &Self::Shading, &render::ToonShadingParams::EyeHighlightExponent)
            .AtLeast(1.0)
            .Field("Shading.SeeThroughEnabled", &Self::Shading, &render::ToonShadingParams::SeeThroughEnabled)
            .Field("Shading.SeeThroughOpacity", &Self::Shading, &render::ToonShadingParams::SeeThroughOpacity)
            .Range(0.0, 1.0)
            .Field("Shading.SpecularStrength", &Self::Shading, &render::ToonShadingParams::SpecularStrength)
            .AtLeast(0.0)
            .Field("Shading.MatCapStrength", &Self::Shading, &render::ToonShadingParams::MatCapStrength)
            .Range(0.0, 1.0)
            .Field("Shading.ScreenAoStrength", &Self::Shading, &render::ToonShadingParams::ScreenAoStrength)
            .Range(0.0, 1.0)
            .Field("Shading.OutlineEnabled", &Self::Shading, &render::ToonShadingParams::OutlineEnabled)
            .Field("Shading.OutlineWidthPixels", &Self::Shading, &render::ToonShadingParams::OutlineWidthPixels)
            .Range(0.0, 32.0)
            .Field("Shading.OutlineMaxWidthM", &Self::Shading, &render::ToonShadingParams::OutlineMaxWidthM)
            .AtLeast(0.0)
            .Field("Shading.OutlineFadeStartM", &Self::Shading, &render::ToonShadingParams::OutlineFadeStartM)
            .AtLeast(0.0)
            .Field("Shading.OutlineFadeEndM", &Self::Shading, &render::ToonShadingParams::OutlineFadeEndM)
            .Field("Shading.OutlineDepthBias", &Self::Shading, &render::ToonShadingParams::OutlineDepthBias)
            .Range(0.0, 0.05)
            .Field("Shading.OutlineDarkTint", &Self::Shading, &render::ToonShadingParams::OutlineDarkTint)
            .Build();
    return Descriptor;
}

core::Result<void> ToonTuningParams::Validate(const ToonTuningParams& Params) {
    // Single-field bounds are the .Range / .AtLeast declarations above; only relations between fields are here.
    const render::ToonShadingParams& Shade = Params.Shading;
    if (Shade.IndirectMaxValueRatio < Shade.IndirectMinValueRatio) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "toon IndirectMaxValueRatio must be at least IndirectMinValueRatio"
        );
    }
    if (Shade.OutlineFadeEndM <= Shade.OutlineFadeStartM) {
        return core::Fail(core::ErrorCode::InvalidData, "toon OutlineFadeEndM must be beyond OutlineFadeStartM");
    }
    return {};
}

render::RenderToonSettings ToonTuningParams::ToRenderSettings(u64 Revision) const {
    render::RenderToonSettings Out{};

    Out.RampRows = {RampDefault, RampSkin, RampSkin, RampHair, RampDefault, RampHair, RampDefault, RampDefault};
    Out.RampRevision = Revision;

    Out.Shading = Shading;
    return Out;
}

// ------------------------------------------------------------------------------------------------
// PostProcessTuningParams
// ------------------------------------------------------------------------------------------------

const core::TypeDescriptor& PostProcessTuningParams::DescribeType() {
    using Self = PostProcessTuningParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "PostProcessTuningParams",
            "Cinematic post-processing look (Bokeh DoF, motion blur, Mip-chain Dual-Kawase bloom, color grading + "
            "3D LUT, screen-space AO)."
        )
            .Field("ExposureCompensationEv", &Self::ExposureCompensationEv)
            .Range(-8.0, 8.0)
            .Field("DofMaxCocRadiusPixels", &Self::DofMaxCocRadiusPixels)
            .Range(1.0, 32.0)
            .Field("MotionBlurEnabled", &Self::MotionBlurEnabled)
            .Field("MotionBlurShutterFraction", &Self::MotionBlurShutterFraction)
            .Range(0.0, 1.0)
            .Field("MotionBlurMaxRadiusPixels", &Self::MotionBlurMaxRadiusPixels)
            .Range(1.0, 64.0)
            .Field("MotionBlurSampleCount", &Self::MotionBlurSampleCount)
            .Range(2.0, 32.0)
            .Field("BloomEnabled", &Self::BloomEnabled)
            .Field("BloomThreshold", &Self::BloomThreshold)
            .AtLeast(0.0)
            .Field("BloomSoftKnee", &Self::BloomSoftKnee)
            .Range(0.0, 1.0)
            .Field("BloomIntensity", &Self::BloomIntensity)
            .Range(0.0, 4.0)
            .Field("BloomScatter", &Self::BloomScatter)
            .Range(0.0, 1.0)
            .Field("BloomMipCount", &Self::BloomMipCount)
            .Range(1.0, 6.0)
            .Field("BloomDiffusionStrength", &Self::BloomDiffusionStrength)
            .Range(0.0, 1.0)
            .Field("BloomDiffusionScatterFraction", &Self::BloomDiffusionScatterFraction)
            .Range(0.0, 1.0)
            .Field("ColorGradingEnabled", &Self::ColorGradingEnabled)
            .Field("ShadowTint", &Self::ShadowTint)
            .Field("MidtoneTint", &Self::MidtoneTint)
            .Field("HighlightTint", &Self::HighlightTint)
            .Field("ShadowMidPivot", &Self::ShadowMidPivot)
            .AtLeast(0.001)
            .Field("MidHighlightPivot", &Self::MidHighlightPivot)
            .AtMost(0.999)
            .Field("Saturation", &Self::Saturation)
            .Range(0.0, 4.0)
            .Field("Contrast", &Self::Contrast)
            .Range(0.001, 4.0)
            .Field("LutPath", &Self::LutPath)
            .Field("LutStrength", &Self::LutStrength)
            .Range(0.0, 1.0)
            .Field("AoEnabled", &Self::AoEnabled)
            .Field("AoRadiusM", &Self::AoRadiusM)
            .Range(0.001, 8.0)
            .Field("AoFalloffRange", &Self::AoFalloffRange)
            .Range(0.001, 1.0)
            .Field("AoPower", &Self::AoPower)
            .Range(0.5, 8.0)
            .Field("AoSliceCount", &Self::AoSliceCount)
            .Range(1.0, 4.0)
            .Field("AoStepsPerSlice", &Self::AoStepsPerSlice)
            .Range(1.0, 8.0)
            .Build();
    return Descriptor;
}

core::Result<void> PostProcessTuningParams::Validate(const PostProcessTuningParams& Params) {
    // Single-field bounds are the .Range / .AtLeast / .AtMost declarations above; only relations between fields are
    // here.
    if (Params.MidHighlightPivot <= Params.ShadowMidPivot) {
        return core::Fail(core::ErrorCode::InvalidData, "post_process MidHighlightPivot must be above ShadowMidPivot");
    }
    return {};
}

void PostProcessTuningParams::ApplyTo(render::RenderPostProcessSettings& Settings) const {
    Settings.ExposureCompensationEv = ExposureCompensationEv;

    Settings.DepthOfField.MaxCocRadiusPixels = DofMaxCocRadiusPixels;

    Settings.MotionBlur.Enabled = MotionBlurEnabled;
    Settings.MotionBlur.ShutterFraction = MotionBlurShutterFraction;
    Settings.MotionBlur.MaxBlurRadiusPixels = MotionBlurMaxRadiusPixels;
    Settings.MotionBlur.SampleCount = MotionBlurSampleCount;

    Settings.Bloom.Enabled = BloomEnabled;
    Settings.Bloom.Threshold = BloomThreshold;
    Settings.Bloom.SoftKnee = BloomSoftKnee;
    Settings.Bloom.Intensity = BloomIntensity;
    Settings.Bloom.Scatter = BloomScatter;
    Settings.Bloom.MipCount = BloomMipCount;
    Settings.Bloom.DiffusionStrength = BloomDiffusionStrength;
    Settings.Bloom.DiffusionScatterFraction = BloomDiffusionScatterFraction;

    Settings.ColorGrading.Enabled = ColorGradingEnabled;
    Settings.ColorGrading.ShadowTint = ShadowTint;
    Settings.ColorGrading.MidtoneTint = MidtoneTint;
    Settings.ColorGrading.HighlightTint = HighlightTint;
    Settings.ColorGrading.ShadowMidPivot = ShadowMidPivot;
    Settings.ColorGrading.MidHighlightPivot = MidHighlightPivot;
    Settings.ColorGrading.Saturation = Saturation;
    Settings.ColorGrading.Contrast = Contrast;
    Settings.ColorGrading.LutStrength = LutStrength;

    Settings.AmbientOcclusion.Enabled = AoEnabled;
    Settings.AmbientOcclusion.RadiusM = AoRadiusM;
    Settings.AmbientOcclusion.FalloffRange = AoFalloffRange;
    Settings.AmbientOcclusion.Power = AoPower;
    Settings.AmbientOcclusion.SliceCount = AoSliceCount;
    Settings.AmbientOcclusion.StepsPerSlice = AoStepsPerSlice;
}

// ------------------------------------------------------------------------------------------------
// EnvironmentTuningParams
// ------------------------------------------------------------------------------------------------

const core::TypeDescriptor& EnvironmentTuningParams::DescribeType() {
    using Self = EnvironmentTuningParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "EnvironmentTuningParams",
            "Volumetric fog: froxel in-scatter (sun + clustered local lights), height fog, spot beams."
        )
            .Field("FogEnabled", &Self::FogEnabled)
            .Field("FogDensity", &Self::FogDensity)
            .Range(0.0, 10.0)
            .Field("HeightFogDensity", &Self::HeightFogDensity)
            .Range(0.0, 10.0)
            .Field("HeightFogBaseY", &Self::HeightFogBaseY)
            .Field("HeightFogFalloff", &Self::HeightFogFalloff)
            .Range(0.0, 100.0)
            .Field("FogAlbedo", &Self::FogAlbedo)
            .Field("Anisotropy", &Self::Anisotropy)
            .Range(-0.95, 0.95)
            .Field("SunScatterScale", &Self::SunScatterScale)
            .Range(0.0, 100.0)
            .Field("LocalLightScatterScale", &Self::LocalLightScatterScale)
            .Range(0.0, 100.0)
            .Field("AmbientRadiance", &Self::AmbientRadiance)
            .Field("MaxDistanceM", &Self::MaxDistanceM)
            .Range(1.0, 2000.0)
            .Field("FroxelTileSizePixels", &Self::FroxelTileSizePixels)
            .Range(4.0, 32.0)
            .Field("FroxelSlices", &Self::FroxelSlices)
            .Range(8.0, 256.0)
            .Field("TemporalBlend", &Self::TemporalBlend)
            .Range(0.0, 0.98)
            .Field("SpotBeamsEnabled", &Self::SpotBeamsEnabled)
            .Field("BeamMaxLights", &Self::BeamMaxLights)
            .Range(0.0, 64.0)
            .Field("BeamSteps", &Self::BeamSteps)
            .Range(4.0, 128.0)
            .EnumField(
                "BeamMethod",
                &Self::BeamMethod,
                core::FieldFlags::Default,
                "How beams are drawn: Analytic (default) or Raymarch (quality reference)"
            )
            .Build();
    return Descriptor;
}

core::Result<void> EnvironmentTuningParams::Validate(const EnvironmentTuningParams& Params) {
    // Every bound is a single-field .Range declaration above; no relations between fields to check.
    (void)Params;
    return {};
}

void EnvironmentTuningParams::ApplyTo(render::RenderVolumetricSettings& Settings) const {
    Settings.Enabled = FogEnabled && (FogDensity > 0.0f || HeightFogDensity > 0.0f);
    Settings.Density = FogDensity;
    Settings.HeightDensity = HeightFogDensity;
    Settings.HeightBaseY = HeightFogBaseY;
    Settings.HeightFalloff = HeightFogFalloff;
    Settings.Albedo = FogAlbedo;
    Settings.Anisotropy = Anisotropy;
    Settings.SunScatterScale = SunScatterScale;
    Settings.LocalLightScatterScale = LocalLightScatterScale;
    Settings.AmbientRadiance = AmbientRadiance;
    Settings.MaxDistanceM = MaxDistanceM;
    Settings.FroxelTileSizePixels = FroxelTileSizePixels;
    Settings.FroxelSlices = FroxelSlices;
    Settings.TemporalBlend = TemporalBlend;
    Settings.SpotBeamsEnabled = SpotBeamsEnabled;
    Settings.BeamMaxLights = BeamMaxLights;
    Settings.BeamSteps = BeamSteps;
    Settings.BeamMethod = BeamMethod;
}

// ------------------------------------------------------------------------------------------------
// .cube 3D LUT
// ------------------------------------------------------------------------------------------------

core::Result<CubeLutStrip> ParseCubeLutToStrip(std::string_view CubeText) {
    u32 Size = 0;
    core::Vec3 DomainMin{0.0f, 0.0f, 0.0f};
    core::Vec3 DomainMax{1.0f, 1.0f, 1.0f};
    std::vector<core::Vec3> Entries;

    usize Cursor = 0;
    while (Cursor <= CubeText.size()) {
        usize LineEnd = CubeText.find('\n', Cursor);
        if (LineEnd == std::string_view::npos) {
            LineEnd = CubeText.size();
        }
        const std::string_view Line = TrimAscii(CubeText.substr(Cursor, LineEnd - Cursor));
        Cursor = LineEnd + 1u;
        if (Line.empty() || Line.front() == '#') {
            continue;
        }

        const auto StartsWith = [&Line](std::string_view Prefix) {
            return Line.size() > Prefix.size() && Line.starts_with(Prefix);
        };
        if (StartsWith("TITLE")) {
            continue;
        }
        if (StartsWith("LUT_1D_SIZE")) {
            return core::Fail(core::ErrorCode::InvalidData, "1D .cube LUTs are not supported (LUT_3D_SIZE required)");
        }
        if (StartsWith("LUT_3D_SIZE")) {
            f32 Parsed = 0.0f;
            if (ParseFloats(TrimAscii(Line.substr(11)), &Parsed, 1u) != 1u || Parsed < 2.0f || Parsed > 64.0f ||
                Parsed != std::floor(Parsed)) {
                return core::Fail(core::ErrorCode::InvalidData, "LUT_3D_SIZE must be an integer within [2, 64]");
            }
            Size = static_cast<u32>(Parsed);
            Entries.reserve(static_cast<usize>(Size) * Size * Size);
            continue;
        }
        if (StartsWith("DOMAIN_MIN") || StartsWith("DOMAIN_MAX")) {
            std::array<f32, 3> Values{};
            if (ParseFloats(TrimAscii(Line.substr(10)), Values.data(), 3u) != 3u) {
                return core::Fail(core::ErrorCode::InvalidData, "DOMAIN_MIN / DOMAIN_MAX require three numbers");
            }
            (StartsWith("DOMAIN_MIN") ? DomainMin : DomainMax) = core::Vec3{Values[0], Values[1], Values[2]};
            continue;
        }
        if ((Line.front() >= 'A' && Line.front() <= 'Z') || (Line.front() >= 'a' && Line.front() <= 'z')) {
            continue;  // Unknown keyword (e.g. LUT_3D_INPUT_RANGE): ignored for forward compatibility.
        }

        std::array<f32, 3> Rgb{};
        if (ParseFloats(Line, Rgb.data(), 3u) != 3u) {
            return core::Fail(core::ErrorCode::InvalidData, "malformed .cube LUT data row (expected three numbers)");
        }
        Entries.emplace_back(Rgb[0], Rgb[1], Rgb[2]);
    }

    if (Size < 2u) {
        return core::Fail(core::ErrorCode::InvalidData, "missing LUT_3D_SIZE");
    }
    const usize Expected = static_cast<usize>(Size) * Size * Size;
    if (Entries.size() != Expected) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(".cube LUT has {} rows, expected {}", Entries.size(), Expected)
        );
    }
    const core::Vec3 Range = DomainMax - DomainMin;
    if (!(Range.x > 1e-6f) || !(Range.y > 1e-6f) || !(Range.z > 1e-6f)) {
        return core::Fail(core::ErrorCode::InvalidData, "DOMAIN_MAX must be greater than DOMAIN_MIN");
    }

    // .cube data order: R varies fastest, then G, then B. Strip layout: X = B * Size + R, Y = G.
    CubeLutStrip Lut{.Size = Size};
    std::vector<u8>& OutStripRgba8 = Lut.StripRgba8;
    OutStripRgba8.assign(Expected * 4ULL, 255u);
    const auto ToByte = [](f32 Value) {
        return static_cast<u8>(std::lround(std::clamp(Value, 0.0f, 1.0f) * 255.0f));
    };
    for (u32 B = 0; B < Size; ++B) {
        for (u32 G = 0; G < Size; ++G) {
            for (u32 Rr = 0; Rr < Size; ++Rr) {
                const core::Vec3 Normalized =
                    (Entries[(static_cast<usize>(B) * Size + G) * Size + Rr] - DomainMin) / Range;
                const usize Px = static_cast<usize>(B) * Size + Rr;
                const usize Base = (static_cast<usize>(G) * Size * Size + Px) * 4ULL;
                OutStripRgba8[Base + 0] = ToByte(Normalized.x);
                OutStripRgba8[Base + 1] = ToByte(Normalized.y);
                OutStripRgba8[Base + 2] = ToByte(Normalized.z);
            }
        }
    }
    return Lut;
}

void RenderLookLutCache::Resolve(
    const platform::VirtualFileSystem& Vfs,
    const PostProcessTuningParams& Params,
    u64 TuningRevision,
    render::RenderColorGradingSettings& OutGrading
) {
    if (!Params.ColorGradingEnabled || Params.LutPath.empty()) {
        OutGrading.LutSize = 0;
        OutGrading.LutStripRgba8.reset();
        return;
    }

    if (Params.LutPath != LoadedPath || TuningRevision != LoadedTuningRevision) {
        LoadedPath = Params.LutPath;
        LoadedTuningRevision = TuningRevision;
        LastError.clear();

        std::string CubeText;
        if (!Vfs.ReadText(LoadedPath, CubeText)) {
            LastError = std::format("failed reading LUT '{}'", LoadedPath);
        } else if (core::Result<CubeLutStrip> Parsed = ParseCubeLutToStrip(CubeText); !Parsed) {
            LastError = std::move(Parsed).error().Message;
        } else if (Strip == nullptr || Parsed->Size != LutSize || *Strip != Parsed->StripRgba8) {
            // Keep the previous shared strip (and revision) when the bytes did not change.
            Strip = std::make_shared<const std::vector<u8>>(std::move(Parsed->StripRgba8));
            LutSize = Parsed->Size;
            ++LutRevision;
        }
        if (!LastError.empty()) {
            Strip.reset();
            LutSize = 0;
        }
    }

    OutGrading.LutSize = LutSize;
    OutGrading.LutRevision = LutRevision;
    OutGrading.LutStripRgba8 = Strip;
}

core::Json RenderLookLutCache::Inspect() const {
    return core::Json{
        {"lut_path", LoadedPath},
        {"lut_size", LutSize},
        {"lut_revision", LutRevision},
        {"last_error", LastError},
    };
}

}  // namespace plana::runtime

template class plana::world::ProfileTuningStore<plana::runtime::ProfiledLookTraits<plana::runtime::ToonTuningParams>>;
template class plana::world::ProfileTuningStore<
    plana::runtime::ProfiledLookTraits<plana::runtime::PostProcessTuningParams>>;
template class plana::world::ProfileTuningStore<
    plana::runtime::ProfiledLookTraits<plana::runtime::EnvironmentTuningParams>>;
template class plana::world::TuningStore<plana::runtime::RenderTuningParams>;
template class plana::world::ProfileTuningStore<plana::runtime::RenderQualityTuningTraits>;
