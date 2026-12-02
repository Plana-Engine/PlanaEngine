#include "plana/runtime/RenderLookTuning.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>

#include "plana/core/CanonicalJson.h"
#include "plana/platform/FileSystem.h"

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

const core::TypeDescriptor& ToonLookParams::DescribeType() {
    using Self = ToonLookParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "ToonLookParams",
            "Subculture NPR/PBR hybrid character shading look (ramp LUT, SSS, rim, face, hair, eye, outline)."
        )
            .Field("RampDefaultShadowThreshold", "RampDefaultShadowThreshold", &Self::RampDefaultShadowThreshold)
            .Field("RampDefaultShadowSoftness", "RampDefaultShadowSoftness", &Self::RampDefaultShadowSoftness)
            .Field("RampDefaultDeepThreshold", "RampDefaultDeepThreshold", &Self::RampDefaultDeepThreshold)
            .Field("RampDefaultDeepSoftness", "RampDefaultDeepSoftness", &Self::RampDefaultDeepSoftness)
            .Field("RampDefaultShadowTint", "RampDefaultShadowTint", &Self::RampDefaultShadowTint)
            .Field("RampDefaultDeepTint", "RampDefaultDeepTint", &Self::RampDefaultDeepTint)
            .Field("RampSkinShadowThreshold", "RampSkinShadowThreshold", &Self::RampSkinShadowThreshold)
            .Field("RampSkinShadowSoftness", "RampSkinShadowSoftness", &Self::RampSkinShadowSoftness)
            .Field("RampSkinDeepThreshold", "RampSkinDeepThreshold", &Self::RampSkinDeepThreshold)
            .Field("RampSkinDeepSoftness", "RampSkinDeepSoftness", &Self::RampSkinDeepSoftness)
            .Field("RampSkinShadowTint", "RampSkinShadowTint", &Self::RampSkinShadowTint)
            .Field("RampSkinDeepTint", "RampSkinDeepTint", &Self::RampSkinDeepTint)
            .Field("RampHairShadowThreshold", "RampHairShadowThreshold", &Self::RampHairShadowThreshold)
            .Field("RampHairShadowSoftness", "RampHairShadowSoftness", &Self::RampHairShadowSoftness)
            .Field("RampHairDeepThreshold", "RampHairDeepThreshold", &Self::RampHairDeepThreshold)
            .Field("RampHairDeepSoftness", "RampHairDeepSoftness", &Self::RampHairDeepSoftness)
            .Field("RampHairShadowTint", "RampHairShadowTint", &Self::RampHairShadowTint)
            .Field("RampHairDeepTint", "RampHairDeepTint", &Self::RampHairDeepTint)
            .Field("DirectLightScale", "DirectLightScale", &Self::DirectLightScale)
            .Field("AmbientScale", "AmbientScale", &Self::AmbientScale)
            .Field("IblFlatten", "IblFlatten", &Self::IblFlatten)
            .Field("MinShadowLight", "MinShadowLight", &Self::MinShadowLight)
            .Field("SssTint", "SssTint", &Self::SssTint)
            .Field("SssStrength", "SssStrength", &Self::SssStrength)
            .Field("RimEnabled", "RimEnabled", &Self::RimEnabled)
            .Field("RimColor", "RimColor", &Self::RimColor)
            .Field("RimStrength", "RimStrength", &Self::RimStrength)
            .Field("RimWidthPixels", "RimWidthPixels", &Self::RimWidthPixels)
            .Field("RimDepthThresholdM", "RimDepthThresholdM", &Self::RimDepthThresholdM)
            .Field("RimShadowSideScale", "RimShadowSideScale", &Self::RimShadowSideScale)
            .Field("FaceSdfSoftness", "FaceSdfSoftness", &Self::FaceSdfSoftness)
            .Field("FaceSphericalNormalBlend", "FaceSphericalNormalBlend", &Self::FaceSphericalNormalBlend)
            .Field("FaceCenterHeightM", "FaceCenterHeightM", &Self::FaceCenterHeightM)
            .Field("FaceRadiusM", "FaceRadiusM", &Self::FaceRadiusM)
            .Field("HairShadowEnabled", "HairShadowEnabled", &Self::HairShadowEnabled)
            .Field("HairShadowOffsetPixels", "HairShadowOffsetPixels", &Self::HairShadowOffsetPixels)
            .Field("HairShadowStrength", "HairShadowStrength", &Self::HairShadowStrength)
            .Field("HairShadowMaxDepthM", "HairShadowMaxDepthM", &Self::HairShadowMaxDepthM)
            .Field("HairSpecularStrength", "HairSpecularStrength", &Self::HairSpecularStrength)
            .Field("HairSpecularExponent", "HairSpecularExponent", &Self::HairSpecularExponent)
            .Field("HairSpecularShift", "HairSpecularShift", &Self::HairSpecularShift)
            .Field("HairSecondaryStrength", "HairSecondaryStrength", &Self::HairSecondaryStrength)
            .Field("HairSecondaryExponent", "HairSecondaryExponent", &Self::HairSecondaryExponent)
            .Field("HairSecondaryShift", "HairSecondaryShift", &Self::HairSecondaryShift)
            .Field("EyeParallaxDepth", "EyeParallaxDepth", &Self::EyeParallaxDepth)
            .Field("EyeHighlightStrength", "EyeHighlightStrength", &Self::EyeHighlightStrength)
            .Field("EyeHighlightExponent", "EyeHighlightExponent", &Self::EyeHighlightExponent)
            .Field("SeeThroughEnabled", "SeeThroughEnabled", &Self::SeeThroughEnabled)
            .Field("SeeThroughOpacity", "SeeThroughOpacity", &Self::SeeThroughOpacity)
            .Field("SpecularStrength", "SpecularStrength", &Self::SpecularStrength)
            .Field("MatCapStrength", "MatCapStrength", &Self::MatCapStrength)
            .Field("OutlineEnabled", "OutlineEnabled", &Self::OutlineEnabled)
            .Field("OutlineWidthPixels", "OutlineWidthPixels", &Self::OutlineWidthPixels)
            .Field("OutlineMaxWidthM", "OutlineMaxWidthM", &Self::OutlineMaxWidthM)
            .Field("OutlineFadeStartM", "OutlineFadeStartM", &Self::OutlineFadeStartM)
            .Field("OutlineFadeEndM", "OutlineFadeEndM", &Self::OutlineFadeEndM)
            .Field("OutlineDepthBias", "OutlineDepthBias", &Self::OutlineDepthBias)
            .Field("OutlineDarkTint", "OutlineDarkTint", &Self::OutlineDarkTint)
            .Build();
    return Descriptor;
}

bool ToonLookParams::Validate(const ToonLookParams& Params, std::string& OutError) {
    const bool RampOk = IsUnitRange(Params.RampDefaultShadowThreshold) &&
        IsUnitRange(Params.RampDefaultDeepThreshold) && IsUnitRange(Params.RampSkinShadowThreshold) &&
        IsUnitRange(Params.RampSkinDeepThreshold) && IsUnitRange(Params.RampHairShadowThreshold) &&
        IsUnitRange(Params.RampHairDeepThreshold) && IsUnitRange(Params.RampDefaultShadowSoftness) &&
        IsUnitRange(Params.RampDefaultDeepSoftness) && IsUnitRange(Params.RampSkinShadowSoftness) &&
        IsUnitRange(Params.RampSkinDeepSoftness) && IsUnitRange(Params.RampHairShadowSoftness) &&
        IsUnitRange(Params.RampHairDeepSoftness);
    const bool TintOk = IsFiniteVec(Params.RampDefaultShadowTint) && IsFiniteVec(Params.RampDefaultDeepTint) &&
        IsFiniteVec(Params.RampSkinShadowTint) && IsFiniteVec(Params.RampSkinDeepTint) &&
        IsFiniteVec(Params.RampHairShadowTint) && IsFiniteVec(Params.RampHairDeepTint) && IsFiniteVec(Params.SssTint) &&
        IsFiniteVec(Params.RimColor) && IsFiniteVec(Params.OutlineDarkTint);
    if (!RampOk || !TintOk) {
        OutError = "character_toon ramp thresholds/softness must be within [0, 1] and tints finite";
        return false;
    }
    if (!(Params.DirectLightScale >= 0.0f) || !(Params.AmbientScale >= 0.0f) || !IsUnitRange(Params.IblFlatten) ||
        !(Params.MinShadowLight >= 0.0f) || !(Params.SssStrength >= 0.0f) || !(Params.RimStrength >= 0.0f)) {
        OutError = "character_toon light/SSS/rim scales must be non-negative (IblFlatten within [0, 1])";
        return false;
    }
    if (!(Params.RimWidthPixels >= 0.0f) || Params.RimWidthPixels > 64.0f || !(Params.RimDepthThresholdM > 0.0f) ||
        !(Params.HairShadowOffsetPixels >= 0.0f) || Params.HairShadowOffsetPixels > 64.0f ||
        !IsUnitRange(Params.HairShadowStrength) || !(Params.HairShadowMaxDepthM > 0.0f) ||
        !IsUnitRange(Params.RimShadowSideScale)) {
        OutError = "character_toon rim / hair-shadow screen-space ranges are out of bounds";
        return false;
    }
    if (!IsUnitRange(Params.FaceSdfSoftness) || !IsUnitRange(Params.FaceSphericalNormalBlend) ||
        !(Params.FaceRadiusM > 0.0f) || !std::isfinite(Params.FaceCenterHeightM)) {
        OutError = "character_toon face parameters are out of bounds";
        return false;
    }
    if (!(Params.HairSpecularExponent >= 1.0f) || !(Params.HairSecondaryExponent >= 1.0f) ||
        !(Params.EyeHighlightExponent >= 1.0f) || !(Params.HairSpecularStrength >= 0.0f) ||
        !(Params.HairSecondaryStrength >= 0.0f) || !(Params.EyeHighlightStrength >= 0.0f) ||
        !std::isfinite(Params.HairSpecularShift) || !std::isfinite(Params.HairSecondaryShift) ||
        !(std::abs(Params.EyeParallaxDepth) <= 0.25f) || !IsUnitRange(Params.SeeThroughOpacity) ||
        !(Params.SpecularStrength >= 0.0f) || !IsUnitRange(Params.MatCapStrength)) {
        OutError = "character_toon hair / eye / specular parameters are out of bounds";
        return false;
    }
    if (!(Params.OutlineWidthPixels >= 0.0f) || Params.OutlineWidthPixels > 32.0f ||
        !(Params.OutlineMaxWidthM >= 0.0f) || !(Params.OutlineFadeStartM >= 0.0f) ||
        !(Params.OutlineFadeEndM > Params.OutlineFadeStartM) || !(Params.OutlineDepthBias >= 0.0f) ||
        Params.OutlineDepthBias > 0.05f) {
        OutError = "character_toon outline parameters are out of bounds";
        return false;
    }
    return true;
}

render::RenderToonSettings ToonLookParams::ToRenderSettings(u64 Revision) const {
    render::RenderToonSettings Out{};

    const render::RenderToonRampRow DefaultRow{
        .ShadowThreshold = RampDefaultShadowThreshold,
        .ShadowSoftness = RampDefaultShadowSoftness,
        .DeepShadowThreshold = RampDefaultDeepThreshold,
        .DeepShadowSoftness = RampDefaultDeepSoftness,
        .ShadowTint = RampDefaultShadowTint,
        .DeepShadowTint = RampDefaultDeepTint,
    };
    const render::RenderToonRampRow SkinRow{
        .ShadowThreshold = RampSkinShadowThreshold,
        .ShadowSoftness = RampSkinShadowSoftness,
        .DeepShadowThreshold = RampSkinDeepThreshold,
        .DeepShadowSoftness = RampSkinDeepSoftness,
        .ShadowTint = RampSkinShadowTint,
        .DeepShadowTint = RampSkinDeepTint,
    };
    const render::RenderToonRampRow HairRow{
        .ShadowThreshold = RampHairShadowThreshold,
        .ShadowSoftness = RampHairShadowSoftness,
        .DeepShadowThreshold = RampHairDeepThreshold,
        .DeepShadowSoftness = RampHairDeepSoftness,
        .ShadowTint = RampHairShadowTint,
        .DeepShadowTint = RampHairDeepTint,
    };
    // Atlas rows are indexed by asset::MaterialPartRole (None, Face, Skin, Hair, Eye, Brow, Cloth, Metal).
    Out.RampRows = {DefaultRow, SkinRow, SkinRow, HairRow, DefaultRow, HairRow, DefaultRow, DefaultRow};
    Out.RampRevision = Revision;

    Out.DirectLightScale = DirectLightScale;
    Out.AmbientScale = AmbientScale;
    Out.IblFlatten = IblFlatten;
    Out.MinShadowLight = MinShadowLight;
    Out.SssTint = SssTint;
    Out.SssStrength = SssStrength;
    Out.RimEnabled = RimEnabled;
    Out.RimColor = RimColor;
    Out.RimStrength = RimStrength;
    Out.RimWidthPixels = RimWidthPixels;
    Out.RimDepthThresholdM = RimDepthThresholdM;
    Out.RimShadowSideScale = RimShadowSideScale;
    Out.FaceSdfSoftness = FaceSdfSoftness;
    Out.FaceSphericalNormalBlend = FaceSphericalNormalBlend;
    Out.FaceCenterHeightM = FaceCenterHeightM;
    Out.FaceRadiusM = FaceRadiusM;
    Out.HairShadowEnabled = HairShadowEnabled;
    Out.HairShadowOffsetPixels = HairShadowOffsetPixels;
    Out.HairShadowStrength = HairShadowStrength;
    Out.HairShadowMaxDepthM = HairShadowMaxDepthM;
    Out.HairSpecularStrength = HairSpecularStrength;
    Out.HairSpecularExponent = HairSpecularExponent;
    Out.HairSpecularShift = HairSpecularShift;
    Out.HairSecondaryStrength = HairSecondaryStrength;
    Out.HairSecondaryExponent = HairSecondaryExponent;
    Out.HairSecondaryShift = HairSecondaryShift;
    Out.EyeParallaxDepth = EyeParallaxDepth;
    Out.EyeHighlightStrength = EyeHighlightStrength;
    Out.EyeHighlightExponent = EyeHighlightExponent;
    Out.SeeThroughEnabled = SeeThroughEnabled;
    Out.SeeThroughOpacity = SeeThroughOpacity;
    Out.SpecularStrength = SpecularStrength;
    Out.MatCapStrength = MatCapStrength;
    Out.OutlineEnabled = OutlineEnabled;
    Out.OutlineWidthPixels = OutlineWidthPixels;
    Out.OutlineMaxWidthM = OutlineMaxWidthM;
    Out.OutlineFadeStartM = OutlineFadeStartM;
    Out.OutlineFadeEndM = OutlineFadeEndM;
    Out.OutlineDepthBias = OutlineDepthBias;
    Out.OutlineDarkTint = OutlineDarkTint;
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
            "Cinematic post-processing look (Bokeh DoF, Mip-chain Dual-Kawase bloom, color grading + 3D LUT)."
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
}

// ------------------------------------------------------------------------------------------------
// ProfiledLookStore
// ------------------------------------------------------------------------------------------------

template <typename ParamsType>
ProfiledLookStore<ParamsType>::ProfiledLookStore() {
    ResetDefaults();
}

template <typename ParamsType>
void ProfiledLookStore<ParamsType>::ResetDefaults() {
    DefaultProfileName = "default";
    Profiles.clear();
    FallbackProfile = ParamsType{};
    Profiles.emplace("default", FallbackProfile);
    ++Revision;
}

template <typename ParamsType>
const ParamsType& ProfiledLookStore<ParamsType>::GetProfile(std::string_view ProfileName) const {
    if (!ProfileName.empty()) {
        const auto Found = Profiles.find(std::string(ProfileName));
        if (Found != Profiles.end()) {
            return Found->second;
        }
    }
    const auto DefIt = Profiles.find(DefaultProfileName);
    if (DefIt != Profiles.end()) {
        return DefIt->second;
    }
    return FallbackProfile;
}

template <typename ParamsType>
bool ProfiledLookStore<ParamsType>::HasProfile(std::string_view ProfileName) const {
    return Profiles.contains(std::string(ProfileName));
}

template <typename ParamsType>
void ProfiledLookStore<ParamsType>::SetProfile(std::string ProfileName, const ParamsType& Params) {
    Profiles[std::move(ProfileName)] = Params;
    ++Revision;
}

template <typename ParamsType>
nlohmann::json ProfiledLookStore<ParamsType>::ToJson() const {
    std::vector<std::string> SortedNames;
    SortedNames.reserve(Profiles.size());
    for (const auto& [Name, _] : Profiles) {
        SortedNames.push_back(Name);
    }
    std::ranges::sort(SortedNames);

    nlohmann::json ProfilesJson = nlohmann::json::object();
    for (const std::string& Name : SortedNames) {
        ProfilesJson[Name] = ParamsType::DescribeType().SerializeToJson(&Profiles.at(Name));
    }
    return nlohmann::json{
        {"schema_version", 1},
        {"default_profile", DefaultProfileName},
        {"profiles", std::move(ProfilesJson)},
    };
}

template <typename ParamsType>
bool ProfiledLookStore<ParamsType>::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    if (!RootJson.is_object()) {
        OutError = std::format("{} root must be a JSON object", ParamsType::DomainLabel());
        return false;
    }
    ProfiledLookStore Staged = *this;
    Staged.Profiles.clear();
    Staged.FallbackProfile = ParamsType{};
    if (!Staged.PatchFromJson(RootJson, OutError)) {
        return false;
    }
    if (Staged.Profiles.empty()) {
        Staged.Profiles.emplace(Staged.DefaultProfileName, Staged.FallbackProfile);
    }
    Staged.Revision = Revision + 1u;
    *this = std::move(Staged);
    return true;
}

template <typename ParamsType>
bool ProfiledLookStore<ParamsType>::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    const char* Label = ParamsType::DomainLabel();
    if (!PatchJson.is_object()) {
        OutError = std::format("{} patch must be a JSON object", Label);
        return false;
    }

    std::string NextDefault = DefaultProfileName;
    auto NextProfiles = Profiles;
    const bool HasStructuredEnvelope =
        PatchJson.contains("schema_version") || PatchJson.contains("default_profile") || PatchJson.contains("profiles");

    if (HasStructuredEnvelope) {
        for (const auto& [Key, Val] : PatchJson.items()) {
            if (Key == "schema_version") {
                if (!Val.is_number_integer() || Val.get<i32>() < 1) {
                    OutError = "schema_version must be a positive integer";
                    return false;
                }
            } else if (Key == "default_profile") {
                if (!Val.is_string() || Val.get_ref<const std::string&>().empty()) {
                    OutError = "default_profile must be a non-empty string";
                    return false;
                }
                NextDefault = Val.get<std::string>();
            } else if (Key == "profiles") {
                if (!Val.is_object()) {
                    OutError = "'profiles' must be a JSON object";
                    return false;
                }
                for (const auto& [ProfName, ProfPatch] : Val.items()) {
                    ParamsType Base = FallbackProfile;
                    if (const auto Existing = NextProfiles.find(ProfName); Existing != NextProfiles.end()) {
                        Base = Existing->second;
                    }
                    if (!ParamsType::DescribeType().PatchFromJson(&Base, ProfPatch, OutError) ||
                        !ParamsType::Validate(Base, OutError)) {
                        return false;
                    }
                    NextProfiles[ProfName] = Base;
                }
            } else {
                OutError = std::format("unknown {} key '{}'", Label, Key);
                return false;
            }
        }
    } else {
        ParamsType Base = GetProfile(NextDefault);
        if (!ParamsType::DescribeType().PatchFromJson(&Base, PatchJson, OutError) ||
            !ParamsType::Validate(Base, OutError)) {
            return false;
        }
        NextProfiles[NextDefault] = Base;
    }

    DefaultProfileName = std::move(NextDefault);
    Profiles = std::move(NextProfiles);
    if (const auto DefIt = Profiles.find(DefaultProfileName); DefIt != Profiles.end()) {
        FallbackProfile = DefIt->second;
    }
    ++Revision;
    return true;
}

template <typename ParamsType>
bool ProfiledLookStore<ParamsType>::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("failed reading '{}'", LogicalOrPhysicalPath);
        return false;
    }
    const nlohmann::json Parsed = nlohmann::json::parse(RawText, nullptr, false);
    if (Parsed.is_discarded()) {
        OutError = std::format("JSON parse error in '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return LoadFromJson(Parsed, OutError);
}

template <typename ParamsType>
bool ProfiledLookStore<ParamsType>::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) const {
    const std::string Dump = core::ToCanonicalJsonText(ToJson());
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Dump)) {
        OutError = std::format("failed writing '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

template <typename ParamsType>
nlohmann::json ProfiledLookStore<ParamsType>::Inspect() const {
    return nlohmann::json{
        {"revision", Revision},
        {"default_profile", DefaultProfileName},
        {"profile_count", Profiles.size()},
        {"config", ToJson()},
    };
}

template class ProfiledLookStore<ToonLookParams>;
template class ProfiledLookStore<PostProcessLookParams>;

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
