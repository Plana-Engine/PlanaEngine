#include "plana/runtime/RenderLookTuning.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>

#include "plana/platform/FileSystem.h"
#include "plana/world/ProfileTuningStoreImpl.h"

namespace plana::runtime {

namespace {

[[nodiscard]] bool IsFiniteVec(const core::Vec3& Value) noexcept {
    return std::isfinite(Value.x) && std::isfinite(Value.y) && std::isfinite(Value.z);
}

[[nodiscard]] bool IsUnitRange(f32 Value) noexcept {
    return std::isfinite(Value) && Value >= 0.0f && Value <= 1.0f;
}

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
// ToonLookParams
// ------------------------------------------------------------------------------------------------

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
const core::TypeDescriptor& ToonLookParams::DescribeType() {
    using Self = ToonLookParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "ToonLookParams",
            "Subculture NPR/PBR hybrid character shading look (ramp LUT, SSS, rim, face, hair, eye, outline)."
        )
            .Field(
                "RampDefaultShadowThreshold",
                "RampDefaultShadowThreshold",
                &Self::RampDefault,
                &render::RenderToonRampRow::ShadowThreshold
            )
            .Field(
                "RampDefaultShadowSoftness",
                "RampDefaultShadowSoftness",
                &Self::RampDefault,
                &render::RenderToonRampRow::ShadowSoftness
            )
            .Field(
                "RampDefaultDeepThreshold",
                "RampDefaultDeepThreshold",
                &Self::RampDefault,
                &render::RenderToonRampRow::DeepShadowThreshold
            )
            .Field(
                "RampDefaultDeepSoftness",
                "RampDefaultDeepSoftness",
                &Self::RampDefault,
                &render::RenderToonRampRow::DeepShadowSoftness
            )
            .Field(
                "RampDefaultShadowTint",
                "RampDefaultShadowTint",
                &Self::RampDefault,
                &render::RenderToonRampRow::ShadowTint
            )
            .Field(
                "RampDefaultDeepTint",
                "RampDefaultDeepTint",
                &Self::RampDefault,
                &render::RenderToonRampRow::DeepShadowTint
            )
            .Field(
                "RampSkinShadowThreshold",
                "RampSkinShadowThreshold",
                &Self::RampSkin,
                &render::RenderToonRampRow::ShadowThreshold
            )
            .Field(
                "RampSkinShadowSoftness",
                "RampSkinShadowSoftness",
                &Self::RampSkin,
                &render::RenderToonRampRow::ShadowSoftness
            )
            .Field(
                "RampSkinDeepThreshold",
                "RampSkinDeepThreshold",
                &Self::RampSkin,
                &render::RenderToonRampRow::DeepShadowThreshold
            )
            .Field(
                "RampSkinDeepSoftness",
                "RampSkinDeepSoftness",
                &Self::RampSkin,
                &render::RenderToonRampRow::DeepShadowSoftness
            )
            .Field("RampSkinShadowTint", "RampSkinShadowTint", &Self::RampSkin, &render::RenderToonRampRow::ShadowTint)
            .Field("RampSkinDeepTint", "RampSkinDeepTint", &Self::RampSkin, &render::RenderToonRampRow::DeepShadowTint)
            .Field(
                "RampHairShadowThreshold",
                "RampHairShadowThreshold",
                &Self::RampHair,
                &render::RenderToonRampRow::ShadowThreshold
            )
            .Field(
                "RampHairShadowSoftness",
                "RampHairShadowSoftness",
                &Self::RampHair,
                &render::RenderToonRampRow::ShadowSoftness
            )
            .Field(
                "RampHairDeepThreshold",
                "RampHairDeepThreshold",
                &Self::RampHair,
                &render::RenderToonRampRow::DeepShadowThreshold
            )
            .Field(
                "RampHairDeepSoftness",
                "RampHairDeepSoftness",
                &Self::RampHair,
                &render::RenderToonRampRow::DeepShadowSoftness
            )
            .Field("RampHairShadowTint", "RampHairShadowTint", &Self::RampHair, &render::RenderToonRampRow::ShadowTint)
            .Field("RampHairDeepTint", "RampHairDeepTint", &Self::RampHair, &render::RenderToonRampRow::DeepShadowTint)
            .Field("DirectLightScale", "DirectLightScale", &Self::Shading, &render::ToonShadingParams::DirectLightScale)
            .Field("AmbientScale", "AmbientScale", &Self::Shading, &render::ToonShadingParams::AmbientScale)
            .Field("IblFlatten", "IblFlatten", &Self::Shading, &render::ToonShadingParams::IblFlatten)
            .Field("MinShadowLight", "MinShadowLight", &Self::Shading, &render::ToonShadingParams::MinShadowLight)
            .Field("LightMax", "LightMax", &Self::Shading, &render::ToonShadingParams::LightMax)
            .Field("RimLightFacing", "RimLightFacing", &Self::Shading, &render::ToonShadingParams::RimLightFacing)
            .Field(
                "IndirectCameraPull",
                "IndirectCameraPull",
                &Self::Shading,
                &render::ToonShadingParams::IndirectCameraPull
            )
            .Field(
                "IndirectHeadSpherical",
                "IndirectHeadSpherical",
                &Self::Shading,
                &render::ToonShadingParams::IndirectHeadSpherical
            )
            .Field(
                "IndirectMaxSaturation",
                "IndirectMaxSaturation",
                &Self::Shading,
                &render::ToonShadingParams::IndirectMaxSaturation
            )
            .Field(
                "IndirectSkinSaturation",
                "IndirectSkinSaturation",
                &Self::Shading,
                &render::ToonShadingParams::IndirectSkinSaturation
            )
            .Field(
                "IndirectMinValueRatio",
                "IndirectMinValueRatio",
                &Self::Shading,
                &render::ToonShadingParams::IndirectMinValueRatio
            )
            .Field("SelfShadowSkipM", "SelfShadowSkipM", &Self::Shading, &render::ToonShadingParams::SelfShadowSkipM)
            .Field(
                "IndirectMaxValueRatio",
                "IndirectMaxValueRatio",
                &Self::Shading,
                &render::ToonShadingParams::IndirectMaxValueRatio
            )
            .Field("SssTint", "SssTint", &Self::Shading, &render::ToonShadingParams::SssTint)
            .Field("SssStrength", "SssStrength", &Self::Shading, &render::ToonShadingParams::SssStrength)
            .Field("RimEnabled", "RimEnabled", &Self::Shading, &render::ToonShadingParams::RimEnabled)
            .Field("RimColor", "RimColor", &Self::Shading, &render::ToonShadingParams::RimColor)
            .Field("RimStrength", "RimStrength", &Self::Shading, &render::ToonShadingParams::RimStrength)
            .Field("RimWidthPixels", "RimWidthPixels", &Self::Shading, &render::ToonShadingParams::RimWidthPixels)
            .Field(
                "RimDepthThresholdM",
                "RimDepthThresholdM",
                &Self::Shading,
                &render::ToonShadingParams::RimDepthThresholdM
            )
            .Field(
                "RimShadowSideScale",
                "RimShadowSideScale",
                &Self::Shading,
                &render::ToonShadingParams::RimShadowSideScale
            )
            .Field("FaceSdfSoftness", "FaceSdfSoftness", &Self::Shading, &render::ToonShadingParams::FaceSdfSoftness)
            .Field(
                "FaceSphericalNormalBlend",
                "FaceSphericalNormalBlend",
                &Self::Shading,
                &render::ToonShadingParams::FaceSphericalNormalBlend
            )
            .Field(
                "FaceCenterHeightM",
                "FaceCenterHeightM",
                &Self::Shading,
                &render::ToonShadingParams::FaceCenterHeightM
            )
            .Field("FaceRadiusM", "FaceRadiusM", &Self::Shading, &render::ToonShadingParams::FaceRadiusM)
            .Field(
                "HairShadowEnabled",
                "HairShadowEnabled",
                &Self::Shading,
                &render::ToonShadingParams::HairShadowEnabled
            )
            .Field(
                "HairShadowOffsetPixels",
                "HairShadowOffsetPixels",
                &Self::Shading,
                &render::ToonShadingParams::HairShadowOffsetPixels
            )
            .Field(
                "HairShadowStrength",
                "HairShadowStrength",
                &Self::Shading,
                &render::ToonShadingParams::HairShadowStrength
            )
            .Field(
                "HairShadowMaxDepthM",
                "HairShadowMaxDepthM",
                &Self::Shading,
                &render::ToonShadingParams::HairShadowMaxDepthM
            )
            .Field(
                "HairSpecularStrength",
                "HairSpecularStrength",
                &Self::Shading,
                &render::ToonShadingParams::HairSpecularStrength
            )
            .Field(
                "HairSpecularExponent",
                "HairSpecularExponent",
                &Self::Shading,
                &render::ToonShadingParams::HairSpecularExponent
            )
            .Field(
                "HairSpecularShift",
                "HairSpecularShift",
                &Self::Shading,
                &render::ToonShadingParams::HairSpecularShift
            )
            .Field(
                "HairSecondaryStrength",
                "HairSecondaryStrength",
                &Self::Shading,
                &render::ToonShadingParams::HairSecondaryStrength
            )
            .Field(
                "HairSecondaryExponent",
                "HairSecondaryExponent",
                &Self::Shading,
                &render::ToonShadingParams::HairSecondaryExponent
            )
            .Field(
                "HairSecondaryShift",
                "HairSecondaryShift",
                &Self::Shading,
                &render::ToonShadingParams::HairSecondaryShift
            )
            .Field("EyeParallaxDepth", "EyeParallaxDepth", &Self::Shading, &render::ToonShadingParams::EyeParallaxDepth)
            .Field(
                "EyeHighlightStrength",
                "EyeHighlightStrength",
                &Self::Shading,
                &render::ToonShadingParams::EyeHighlightStrength
            )
            .Field(
                "EyeHighlightExponent",
                "EyeHighlightExponent",
                &Self::Shading,
                &render::ToonShadingParams::EyeHighlightExponent
            )
            .Field(
                "SeeThroughEnabled",
                "SeeThroughEnabled",
                &Self::Shading,
                &render::ToonShadingParams::SeeThroughEnabled
            )
            .Field(
                "SeeThroughOpacity",
                "SeeThroughOpacity",
                &Self::Shading,
                &render::ToonShadingParams::SeeThroughOpacity
            )
            .Field("SpecularStrength", "SpecularStrength", &Self::Shading, &render::ToonShadingParams::SpecularStrength)
            .Field("MatCapStrength", "MatCapStrength", &Self::Shading, &render::ToonShadingParams::MatCapStrength)
            .Field("ScreenAoStrength", "ScreenAoStrength", &Self::Shading, &render::ToonShadingParams::ScreenAoStrength)
            .Field("OutlineEnabled", "OutlineEnabled", &Self::Shading, &render::ToonShadingParams::OutlineEnabled)
            .Field(
                "OutlineWidthPixels",
                "OutlineWidthPixels",
                &Self::Shading,
                &render::ToonShadingParams::OutlineWidthPixels
            )
            .Field("OutlineMaxWidthM", "OutlineMaxWidthM", &Self::Shading, &render::ToonShadingParams::OutlineMaxWidthM)
            .Field(
                "OutlineFadeStartM",
                "OutlineFadeStartM",
                &Self::Shading,
                &render::ToonShadingParams::OutlineFadeStartM
            )
            .Field("OutlineFadeEndM", "OutlineFadeEndM", &Self::Shading, &render::ToonShadingParams::OutlineFadeEndM)
            .Field("OutlineDepthBias", "OutlineDepthBias", &Self::Shading, &render::ToonShadingParams::OutlineDepthBias)
            .Field("OutlineDarkTint", "OutlineDarkTint", &Self::Shading, &render::ToonShadingParams::OutlineDarkTint)
            .Build();
    return Descriptor;
}

bool ToonLookParams::Validate(const ToonLookParams& Params, std::string& OutError) {
    const render::ToonShadingParams& Shade = Params.Shading;
    bool RampOk = true;
    for (const render::RenderToonRampRow* Row : {&Params.RampDefault, &Params.RampSkin, &Params.RampHair}) {
        RampOk = RampOk && IsUnitRange(Row->ShadowThreshold) && IsUnitRange(Row->DeepShadowThreshold) &&
            IsUnitRange(Row->ShadowSoftness) && IsUnitRange(Row->DeepShadowSoftness) && IsFiniteVec(Row->ShadowTint) &&
            IsFiniteVec(Row->DeepShadowTint);
    }
    const bool TintOk = IsFiniteVec(Shade.SssTint) && IsFiniteVec(Shade.RimColor) && IsFiniteVec(Shade.OutlineDarkTint);
    if (!RampOk || !TintOk) {
        OutError = "character_toon ramp thresholds/softness must be within [0, 1] and tints finite";
        return false;
    }
    if (!(Shade.DirectLightScale >= 0.0f) || !(Shade.AmbientScale >= 0.0f) || !IsUnitRange(Shade.IblFlatten) ||
        !(Shade.MinShadowLight >= 0.0f) || !(Shade.SssStrength >= 0.0f) || !(Shade.RimStrength >= 0.0f)) {
        OutError = "character_toon light/SSS/rim scales must be non-negative (IblFlatten within [0, 1])";
        return false;
    }
    if (!(Shade.LightMax > 0.0f) || !std::isfinite(Shade.LightMax) || !IsUnitRange(Shade.RimLightFacing)) {
        OutError = "character_toon LightMax must be positive and RimLightFacing within [0, 1]";
        return false;
    }
    if (!IsUnitRange(Shade.IndirectCameraPull) || !IsUnitRange(Shade.IndirectHeadSpherical) ||
        !IsUnitRange(Shade.IndirectMaxSaturation) || !IsUnitRange(Shade.IndirectSkinSaturation) ||
        !(Shade.IndirectMinValueRatio >= 0.0f) || !(Shade.IndirectMaxValueRatio >= Shade.IndirectMinValueRatio) ||
        !std::isfinite(Shade.IndirectMaxValueRatio) || !(Shade.SelfShadowSkipM >= 0.0f) ||
        Shade.SelfShadowSkipM > 4.0f) {
        OutError =
            "character_toon indirect pull/spherical/saturation must be within [0, 1] and "
            "0 <= IndirectMinValueRatio <= IndirectMaxValueRatio, SelfShadowSkipM within [0, 4] m";
        return false;
    }
    if (!(Shade.RimWidthPixels >= 0.0f) || Shade.RimWidthPixels > 64.0f || !(Shade.RimDepthThresholdM > 0.0f) ||
        !(Shade.HairShadowOffsetPixels >= 0.0f) || Shade.HairShadowOffsetPixels > 64.0f ||
        !IsUnitRange(Shade.HairShadowStrength) || !(Shade.HairShadowMaxDepthM > 0.0f) ||
        !IsUnitRange(Shade.RimShadowSideScale)) {
        OutError = "character_toon rim / hair-shadow screen-space ranges are out of bounds";
        return false;
    }
    if (!IsUnitRange(Shade.FaceSdfSoftness) || !IsUnitRange(Shade.FaceSphericalNormalBlend) ||
        !(Shade.FaceRadiusM > 0.0f) || !std::isfinite(Shade.FaceCenterHeightM)) {
        OutError = "character_toon face parameters are out of bounds";
        return false;
    }
    if (!(Shade.HairSpecularExponent >= 1.0f) || !(Shade.HairSecondaryExponent >= 1.0f) ||
        !(Shade.EyeHighlightExponent >= 1.0f) || !(Shade.HairSpecularStrength >= 0.0f) ||
        !(Shade.HairSecondaryStrength >= 0.0f) || !(Shade.EyeHighlightStrength >= 0.0f) ||
        !std::isfinite(Shade.HairSpecularShift) || !std::isfinite(Shade.HairSecondaryShift) ||
        !(std::abs(Shade.EyeParallaxDepth) <= 0.25f) || !IsUnitRange(Shade.SeeThroughOpacity) ||
        !(Shade.SpecularStrength >= 0.0f) || !IsUnitRange(Shade.MatCapStrength) ||
        !IsUnitRange(Shade.ScreenAoStrength)) {
        OutError = "character_toon hair / eye / specular / ScreenAoStrength parameters are out of bounds";
        return false;
    }
    if (!(Shade.OutlineWidthPixels >= 0.0f) || Shade.OutlineWidthPixels > 32.0f || !(Shade.OutlineMaxWidthM >= 0.0f) ||
        !(Shade.OutlineFadeStartM >= 0.0f) || !(Shade.OutlineFadeEndM > Shade.OutlineFadeStartM) ||
        !(Shade.OutlineDepthBias >= 0.0f) || Shade.OutlineDepthBias > 0.05f) {
        OutError = "character_toon outline parameters are out of bounds";
        return false;
    }
    return true;
}

render::RenderToonSettings ToonLookParams::ToRenderSettings(u64 Revision) const {
    render::RenderToonSettings Out{};

    Out.RampRows = {RampDefault, RampSkin, RampSkin, RampHair, RampDefault, RampHair, RampDefault, RampDefault};
    Out.RampRevision = Revision;

    Out.Shading = Shading;
    return Out;
}

// ------------------------------------------------------------------------------------------------
// PostProcessLookParams
// ------------------------------------------------------------------------------------------------

const core::TypeDescriptor& PostProcessLookParams::DescribeType() {
    using Self = PostProcessLookParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "PostProcessLookParams",
            "Cinematic post-processing look (Bokeh DoF, Mip-chain Dual-Kawase bloom, color grading + 3D LUT, "
            "screen-space AO)."
        )
            .Field("DofEnabled", "DofEnabled", &Self::DofEnabled)
            .Field("DofMaxCocRadiusPixels", "DofMaxCocRadiusPixels", &Self::DofMaxCocRadiusPixels)
            .Field("BloomEnabled", "BloomEnabled", &Self::BloomEnabled)
            .Field("BloomThreshold", "BloomThreshold", &Self::BloomThreshold)
            .Field("BloomSoftKnee", "BloomSoftKnee", &Self::BloomSoftKnee)
            .Field("BloomIntensity", "BloomIntensity", &Self::BloomIntensity)
            .Field("BloomScatter", "BloomScatter", &Self::BloomScatter)
            .Field("BloomMipCount", "BloomMipCount", &Self::BloomMipCount)
            .Field("ColorGradingEnabled", "ColorGradingEnabled", &Self::ColorGradingEnabled)
            .Field("ShadowTint", "ShadowTint", &Self::ShadowTint)
            .Field("MidtoneTint", "MidtoneTint", &Self::MidtoneTint)
            .Field("HighlightTint", "HighlightTint", &Self::HighlightTint)
            .Field("ShadowMidPivot", "ShadowMidPivot", &Self::ShadowMidPivot)
            .Field("MidHighlightPivot", "MidHighlightPivot", &Self::MidHighlightPivot)
            .Field("Saturation", "Saturation", &Self::Saturation)
            .Field("Contrast", "Contrast", &Self::Contrast)
            .Field("LutPath", "LutPath", &Self::LutPath)
            .Field("LutStrength", "LutStrength", &Self::LutStrength)
            .Field("AoEnabled", "AoEnabled", &Self::AoEnabled)
            .Field("AoRadiusM", "AoRadiusM", &Self::AoRadiusM)
            .Field("AoFalloffRange", "AoFalloffRange", &Self::AoFalloffRange)
            .Field("AoPower", "AoPower", &Self::AoPower)
            .Field("AoSliceCount", "AoSliceCount", &Self::AoSliceCount)
            .Field("AoStepsPerSlice", "AoStepsPerSlice", &Self::AoStepsPerSlice)
            .Build();
    return Descriptor;
}

bool PostProcessLookParams::Validate(const PostProcessLookParams& Params, std::string& OutError) {
    if (!(Params.DofMaxCocRadiusPixels >= 1.0f) || Params.DofMaxCocRadiusPixels > 32.0f) {
        OutError = "post_process depth-of-field parameters are out of bounds";
        return false;
    }
    if (!(Params.BloomThreshold >= 0.0f) || !IsUnitRange(Params.BloomSoftKnee) || !(Params.BloomIntensity >= 0.0f) ||
        Params.BloomIntensity > 4.0f || !IsUnitRange(Params.BloomScatter) || Params.BloomMipCount < 1u ||
        Params.BloomMipCount > 6u) {
        OutError = "post_process bloom parameters are out of bounds (BloomMipCount within [1, 6])";
        return false;
    }
    if (!IsFiniteVec(Params.ShadowTint) || !IsFiniteVec(Params.MidtoneTint) || !IsFiniteVec(Params.HighlightTint) ||
        !(Params.ShadowMidPivot > 0.0f) || !(Params.MidHighlightPivot > Params.ShadowMidPivot) ||
        !(Params.MidHighlightPivot < 1.0f) || !(Params.Saturation >= 0.0f) || Params.Saturation > 4.0f ||
        !(Params.Contrast > 0.0f) || Params.Contrast > 4.0f || !IsUnitRange(Params.LutStrength)) {
        OutError = "post_process color grading parameters are out of bounds";
        return false;
    }
    if (!(Params.AoRadiusM > 0.0f) || Params.AoRadiusM > 8.0f || !(Params.AoFalloffRange > 0.0f) ||
        Params.AoFalloffRange > 1.0f || !(Params.AoPower >= 0.5f) || Params.AoPower > 8.0f ||
        Params.AoSliceCount < 1u || Params.AoSliceCount > 4u || Params.AoStepsPerSlice < 1u ||
        Params.AoStepsPerSlice > 8u) {
        OutError =
            "post_process AO parameters are out of bounds (AoRadiusM within (0, 8], AoFalloffRange within (0, 1], "
            "AoPower within [0.5, 8], AoSliceCount within [1, 4], AoStepsPerSlice within [1, 8])";
        return false;
    }
    return true;
}

void PostProcessLookParams::ApplyTo(render::RenderPostProcessSettings& Settings) const {
    Settings.DepthOfField.Enabled = DofEnabled;
    Settings.DepthOfField.MaxCocRadiusPixels = DofMaxCocRadiusPixels;

    Settings.Bloom.Enabled = BloomEnabled;
    Settings.Bloom.Threshold = BloomThreshold;
    Settings.Bloom.SoftKnee = BloomSoftKnee;
    Settings.Bloom.Intensity = BloomIntensity;
    Settings.Bloom.Scatter = BloomScatter;
    Settings.Bloom.MipCount = BloomMipCount;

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
// EnvironmentLookParams
// ------------------------------------------------------------------------------------------------

const core::TypeDescriptor& EnvironmentLookParams::DescribeType() {
    using Self = EnvironmentLookParams;
    static const std::array<core::EnumEntry, 2> BeamMethodOptions = {{
        {.Name = "Raymarch", .Value = static_cast<i64>(render::SpotBeamMethod::Raymarch)},
        {.Name = "Analytic", .Value = static_cast<i64>(render::SpotBeamMethod::Analytic)},
    }};
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "EnvironmentLookParams",
            "Volumetric fog: froxel in-scatter (sun + clustered local lights), height fog, spot beams."
        )
            .Field("FogEnabled", "FogEnabled", &Self::FogEnabled)
            .Field("FogDensity", "FogDensity", &Self::FogDensity)
            .Field("HeightFogDensity", "HeightFogDensity", &Self::HeightFogDensity)
            .Field("HeightFogBaseY", "HeightFogBaseY", &Self::HeightFogBaseY)
            .Field("HeightFogFalloff", "HeightFogFalloff", &Self::HeightFogFalloff)
            .Field("FogAlbedo", "FogAlbedo", &Self::FogAlbedo)
            .Field("Anisotropy", "Anisotropy", &Self::Anisotropy)
            .Field("SunScatterScale", "SunScatterScale", &Self::SunScatterScale)
            .Field("LocalLightScatterScale", "LocalLightScatterScale", &Self::LocalLightScatterScale)
            .Field("AmbientRadiance", "AmbientRadiance", &Self::AmbientRadiance)
            .Field("MaxDistanceM", "MaxDistanceM", &Self::MaxDistanceM)
            .Field("FroxelTileSizePixels", "FroxelTileSizePixels", &Self::FroxelTileSizePixels)
            .Field("FroxelSlices", "FroxelSlices", &Self::FroxelSlices)
            .Field("TemporalBlend", "TemporalBlend", &Self::TemporalBlend)
            .Field("SpotBeamRaymarch", "SpotBeamRaymarch", &Self::SpotBeamRaymarch)
            .Field("BeamMaxLights", "BeamMaxLights", &Self::BeamMaxLights)
            .Field("BeamSteps", "BeamSteps", &Self::BeamSteps)
            .EnumField(
                "BeamMethod",
                "BeamMethod",
                &Self::BeamMethod,
                BeamMethodOptions,
                core::FieldFlags::Default,
                "How beams are drawn: Analytic (default) or Raymarch (quality reference)"
            )
            .Field(
                "StableFroxels",
                "StableFroxels",
                &Self::StableFroxels,
                core::FieldFlags::Default,
                "XY jitter + neighborhood-clamped history + apply blur (false = M7 froxel path)"
            )
            .Build();
    return Descriptor;
}

bool EnvironmentLookParams::Validate(const EnvironmentLookParams& Params, std::string& OutError) {
    const auto InRange = [](f32 Value, f32 Lo, f32 Hi) {
        return std::isfinite(Value) && Value >= Lo && Value <= Hi;
    };
    if (!InRange(Params.FogDensity, 0.0f, 10.0f) || !InRange(Params.HeightFogDensity, 0.0f, 10.0f) ||
        !std::isfinite(Params.HeightFogBaseY) || !InRange(Params.HeightFogFalloff, 0.0f, 100.0f)) {
        OutError = "environment fog density parameters are out of bounds";
        return false;
    }
    if (!IsFiniteVec(Params.FogAlbedo) || !IsFiniteVec(Params.AmbientRadiance) ||
        !InRange(Params.Anisotropy, -0.95f, 0.95f) || !InRange(Params.SunScatterScale, 0.0f, 100.0f) ||
        !InRange(Params.LocalLightScatterScale, 0.0f, 100.0f)) {
        OutError = "environment scattering parameters are out of bounds (Anisotropy within [-0.95, 0.95])";
        return false;
    }
    if (!InRange(Params.MaxDistanceM, 1.0f, 2000.0f) || Params.FroxelTileSizePixels < 4u ||
        Params.FroxelTileSizePixels > 32u || Params.FroxelSlices < 8u || Params.FroxelSlices > 256u ||
        !IsUnitRange(Params.TemporalBlend) || Params.TemporalBlend > 0.98f) {
        OutError = "environment froxel grid parameters are out of bounds (tile 4..32 px, 8..256 slices)";
        return false;
    }
    if (Params.BeamMaxLights > 64u || Params.BeamSteps < 4u || Params.BeamSteps > 128u) {
        OutError = "environment beam parameters are out of bounds (BeamMaxLights <= 64, BeamSteps 4..128)";
        return false;
    }
    return true;
}

void EnvironmentLookParams::ApplyTo(render::RenderVolumetricSettings& Settings) const {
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
    Settings.SpotBeamRaymarch = SpotBeamRaymarch;
    Settings.BeamMaxLights = BeamMaxLights;
    Settings.BeamSteps = BeamSteps;
    Settings.BeamMethod = BeamMethod;
    Settings.StableFroxels = StableFroxels;
}

// ------------------------------------------------------------------------------------------------
// .cube 3D LUT
// ------------------------------------------------------------------------------------------------

bool ParseCubeLutToStrip(
    std::string_view CubeText,
    u32& OutSize,
    std::vector<u8>& OutStripRgba8,
    std::string& OutError
) {
    OutSize = 0;
    OutStripRgba8.clear();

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
            OutError = "1D .cube LUTs are not supported (LUT_3D_SIZE required)";
            return false;
        }
        if (StartsWith("LUT_3D_SIZE")) {
            f32 Parsed = 0.0f;
            if (ParseFloats(TrimAscii(Line.substr(11)), &Parsed, 1u) != 1u || Parsed < 2.0f || Parsed > 64.0f ||
                Parsed != std::floor(Parsed)) {
                OutError = "LUT_3D_SIZE must be an integer within [2, 64]";
                return false;
            }
            Size = static_cast<u32>(Parsed);
            Entries.reserve(static_cast<usize>(Size) * Size * Size);
            continue;
        }
        if (StartsWith("DOMAIN_MIN") || StartsWith("DOMAIN_MAX")) {
            std::array<f32, 3> Values{};
            if (ParseFloats(TrimAscii(Line.substr(10)), Values.data(), 3u) != 3u) {
                OutError = "DOMAIN_MIN / DOMAIN_MAX require three numbers";
                return false;
            }
            (StartsWith("DOMAIN_MIN") ? DomainMin : DomainMax) = core::Vec3{Values[0], Values[1], Values[2]};
            continue;
        }
        if ((Line.front() >= 'A' && Line.front() <= 'Z') || (Line.front() >= 'a' && Line.front() <= 'z')) {
            continue;  // Unknown keyword (e.g. LUT_3D_INPUT_RANGE): ignored for forward compatibility.
        }

        std::array<f32, 3> Rgb{};
        if (ParseFloats(Line, Rgb.data(), 3u) != 3u) {
            OutError = "malformed .cube LUT data row (expected three numbers)";
            return false;
        }
        Entries.emplace_back(Rgb[0], Rgb[1], Rgb[2]);
    }

    if (Size < 2u) {
        OutError = "missing LUT_3D_SIZE";
        return false;
    }
    const usize Expected = static_cast<usize>(Size) * Size * Size;
    if (Entries.size() != Expected) {
        OutError = std::format(".cube LUT has {} rows, expected {}", Entries.size(), Expected);
        return false;
    }
    const core::Vec3 Range = DomainMax - DomainMin;
    if (!(Range.x > 1e-6f) || !(Range.y > 1e-6f) || !(Range.z > 1e-6f)) {
        OutError = "DOMAIN_MAX must be greater than DOMAIN_MIN";
        return false;
    }

    // .cube data order: R varies fastest, then G, then B. Strip layout: X = B * Size + R, Y = G.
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
    OutSize = Size;
    return true;
}

void RenderLookLutCache::Resolve(
    const platform::VirtualFileSystem& Vfs,
    const PostProcessLookParams& Params,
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
        u32 ParsedSize = 0;
        std::vector<u8> ParsedStrip;
        if (!Vfs.ReadText(LoadedPath, CubeText)) {
            LastError = std::format("failed reading LUT '{}'", LoadedPath);
        } else if (ParseCubeLutToStrip(CubeText, ParsedSize, ParsedStrip, LastError)) {
            // Keep the previous shared strip (and revision) when the bytes did not change.
            if (Strip == nullptr || ParsedSize != LutSize || *Strip != ParsedStrip) {
                Strip = std::make_shared<const std::vector<u8>>(std::move(ParsedStrip));
                LutSize = ParsedSize;
                ++LutRevision;
            }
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

nlohmann::json RenderLookLutCache::Inspect() const {
    return nlohmann::json{
        {"lut_path", LoadedPath},
        {"lut_size", LutSize},
        {"lut_revision", LutRevision},
        {"last_error", LastError},
    };
}

}  // namespace plana::runtime

template class plana::world::ProfileTuningStore<plana::runtime::ProfiledLookTraits<plana::runtime::ToonLookParams>>;
template class plana::world::ProfileTuningStore<
    plana::runtime::ProfiledLookTraits<plana::runtime::PostProcessLookParams>>;
template class plana::world::ProfileTuningStore<
    plana::runtime::ProfiledLookTraits<plana::runtime::EnvironmentLookParams>>;
