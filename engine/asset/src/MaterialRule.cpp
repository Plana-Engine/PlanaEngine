#include "plana/asset/MaterialRule.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::asset {

namespace {

constexpr std::array<std::pair<std::string_view, MaterialPartRole>, 8> PartRoleNames = {{
    {"None", MaterialPartRole::None},
    {"Face", MaterialPartRole::Face},
    {"Skin", MaterialPartRole::Skin},
    {"Hair", MaterialPartRole::Hair},
    {"Eye", MaterialPartRole::Eye},
    {"Brow", MaterialPartRole::Brow},
    {"Cloth", MaterialPartRole::Cloth},
    {"Metal", MaterialPartRole::Metal},
}};

constexpr std::array<std::pair<std::string_view, ShadingModelId>, 3> ShadingModelNames = {{
    {"LitPbr", ShadingModelId::LitPbr},
    {"Unlit", ShadingModelId::Unlit},
    {"Toon", ShadingModelId::Toon},
}};

[[nodiscard]] bool EqualsIgnoreCase(std::string_view A, std::string_view B) noexcept {
    if (A.size() != B.size()) {
        return false;
    }
    for (usize Index = 0; Index < A.size(); ++Index) {
        const auto Lower = [](char C) {
            return (C >= 'A' && C <= 'Z') ? static_cast<char>(C - 'A' + 'a') : C;
        };
        if (Lower(A[Index]) != Lower(B[Index])) {
            return false;
        }
    }
    return true;
}

constexpr std::array<std::pair<std::string_view, MaterialAlphaMode>, 3> AlphaModeNames = {{
    {"Opaque", MaterialAlphaMode::Opaque},
    {"Mask", MaterialAlphaMode::Mask},
    {"Blend", MaterialAlphaMode::Blend},
}};

std::vector<std::string_view> CollectRuleFieldKeys() {
    std::vector<std::string_view> Keys;
    for (const core::FieldDescriptor& Field : MaterialLook::DescribeType().Fields) {
        Keys.emplace_back(Field.JsonKey);
    }
    return Keys;
}

void ReadColor(core::JsonObjectReader& Reader, std::string_view Key, std::span<f32> Out, usize MinCount) {
    std::optional<std::vector<f32>> Values;
    Reader.Read(Key, Values);
    if (!Values) {
        return;
    }
    if (Values->size() < MinCount || Values->size() > Out.size()) {
        Reader.Fail(Key, std::format("must have {} to {} numbers", MinCount, Out.size()));
        return;
    }
    if (!std::ranges::all_of(*Values, [](f32 Value) {
            return std::isfinite(Value);
        })) {
        Reader.Fail(Key, "must contain finite numbers");
        return;
    }
    std::ranges::copy(*Values, Out.begin());
}

void ReadPbrFields(core::JsonObjectReader& Reader, MaterialBinaryDescription& Next) {
    ReadColor(Reader, "base_color", Next.BaseColorFactor, 3u);
    ReadColor(Reader, "emissive_nits", Next.EmissiveNits, 3u);
    Reader.Read("metallic", Next.MetallicFactor);
    Reader.Read("roughness", Next.RoughnessFactor);
    Reader.Read("normal_scale", Next.NormalScale);
    Reader.Read("occlusion_strength", Next.OcclusionStrength);
    Reader.Read("alpha_cutoff", Next.AlphaCutoff);
    std::optional<bool> DoubleSided;
    Reader.Read("double_sided", DoubleSided);
    if (DoubleSided) {
        Next.DoubleSided = *DoubleSided ? 1u : 0u;
    }
    std::optional<std::string> AlphaModeName;
    Reader.Read("alpha_mode", AlphaModeName);
    if (AlphaModeName) {
        const auto Mode = std::ranges::find_if(AlphaModeNames, [&AlphaModeName](const auto& Entry) {
            return EqualsIgnoreCase(*AlphaModeName, Entry.first);
        });
        if (Mode == AlphaModeNames.end()) {
            Reader.Fail("alpha_mode", "must be Opaque, Mask or Blend");
        } else {
            Next.AlphaMode = Mode->second;
        }
    }
}

bool ReadNumbers(core::JsonObjectReader& Reader, std::string_view Key, std::span<f32> Out) {
    std::optional<std::vector<f32>> Numbers;
    Reader.Read(Key, Numbers);
    if (!Numbers) {
        return false;
    }
    if (Numbers->empty() || Numbers->size() > Out.size()) {
        Reader.Fail(Key, std::format("must be an array of 1..{} numbers", Out.size()));
        return false;
    }
    std::ranges::copy(*Numbers, Out.begin());
    return true;
}

}  // namespace

const core::TypeDescriptor& MaterialLook::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<MaterialLook>("A material's look in the cook.json / .material.json rule vocabulary")
            .EnumField("ShadingModel", &MaterialLook::ShadingModel)
            .EnumField("Role", &MaterialLook::Role)
            .Field("BaseColor", &MaterialLook::BaseColor)
            .LinearColor()
            .Describe("Base color rgb and alpha, multiplied with the albedo texture")
            .Field("EmissiveNits", &MaterialLook::EmissiveNits)
            .LinearColor()
            .Describe("Light the surface gives off, rgb in nits: a lit window ~ 100, a neon sign ~ 1000")
            .Field("Metallic", &MaterialLook::Metallic)
            .Range(0.0, 1.0)
            .Field("Roughness", &MaterialLook::Roughness)
            .Range(0.0, 1.0)
            .Field("NormalScale", &MaterialLook::NormalScale)
            .Field("OcclusionStrength", &MaterialLook::OcclusionStrength)
            .Range(0.0, 1.0)
            .EnumField("AlphaMode", &MaterialLook::AlphaMode)
            .Field("AlphaCutoff", &MaterialLook::AlphaCutoff)
            .Range(0.0, 1.0)
            .Field("DoubleSided", &MaterialLook::DoubleSided)
            .Field("Outline", &MaterialLook::Outline)
            .Field("SeeThrough", &MaterialLook::SeeThrough)
            .Field("EyeParallax", &MaterialLook::EyeParallax)
            .Field("FabricSheen", &MaterialLook::FabricSheen)
            .Field("FaceFeatureMap", &MaterialLook::FaceFeatureMap)
            .Field("CustomParams", &MaterialLook::CustomParams)
            .Describe("Toon: ShadingShift, ShadingToony, ShadeColor luminance, (reserved)")
            .Field("ToonParams", &MaterialLook::ToonParams)
            .Describe("Toon: OutlineWidthScale, RimScale, SpecularScale, ShadowScale")
            .Field("ShadeColor", &MaterialLook::ShadeColor)
            .LinearColor()
            .Field("OutlineColor", &MaterialLook::OutlineColor)
            .LinearColor()
            .Describe("Outline rgb tint, a = blend toward it")
            .Field("Ior", &MaterialLook::Ior)
            .AtLeast(0.0)
            .Describe("0 (infinite) or at least 1")
            .Field("SpecularFactor", &MaterialLook::SpecularFactor)
            .Range(0.0, 1.0)
            .Field("SpecularColor", &MaterialLook::SpecularColor)
            .LinearColor()
            .Field("Clearcoat", &MaterialLook::Clearcoat)
            .Describe("Clearcoat factor, roughness")
            .Field("DetailUvScale", &MaterialLook::DetailUvScale)
            .Field("DetailNormalScale", &MaterialLook::DetailNormalScale)
            .Build();
    return Descriptor;
}

MaterialLook ReadMaterialLook(const MaterialBinaryDescription& Description) {
    const auto HasFlag = [&Description](u32 Flag) {
        return (Description.ToonFlags & Flag) != 0u;
    };
    const auto& Base = Description.BaseColorFactor;
    const auto& Emissive = Description.EmissiveNits;
    const auto& Shade = Description.ShadeColorFactor;
    const auto& Specular = Description.SpecularColorFactor;
    const auto ToVec4 = [](const std::array<f32, 4>& Values) {
        return core::Vec4{Values[0], Values[1], Values[2], Values[3]};
    };
    return MaterialLook{
        .ShadingModel = Description.ShadingModel,
        .Role = Description.PartRole,
        .BaseColor = ToVec4(Base),
        .EmissiveNits = {Emissive[0], Emissive[1], Emissive[2]},
        .Metallic = Description.MetallicFactor,
        .Roughness = Description.RoughnessFactor,
        .NormalScale = Description.NormalScale,
        .OcclusionStrength = Description.OcclusionStrength,
        .AlphaMode = Description.AlphaMode,
        .AlphaCutoff = Description.AlphaCutoff,
        .DoubleSided = Description.DoubleSided != 0u,
        .Outline = !HasFlag(MaterialToonFlags::DisableOutline),
        .SeeThrough = !HasFlag(MaterialToonFlags::DisableSeeThrough),
        .EyeParallax = HasFlag(MaterialToonFlags::EyeParallax),
        .FabricSheen = HasFlag(MaterialToonFlags::FabricSheen),
        .FaceFeatureMap = HasFlag(MaterialToonFlags::FaceFeatureMap),
        .CustomParams = ToVec4(Description.CustomParams),
        .ToonParams = ToVec4(Description.ToonParams),
        .ShadeColor = {Shade[0], Shade[1], Shade[2]},
        .OutlineColor = ToVec4(Description.OutlineColor),
        .Ior = Description.Ior,
        .SpecularFactor = Description.SpecularFactor,
        .SpecularColor = {Specular[0], Specular[1], Specular[2]},
        .Clearcoat = {Description.ClearcoatFactor, Description.ClearcoatRoughnessFactor},
        .DetailUvScale = Description.DetailUvScale,
        .DetailNormalScale = Description.DetailNormalScale,
    };
}

std::span<const std::string_view> MaterialRuleFieldKeys() {
    static const std::vector<std::string_view> Keys = CollectRuleFieldKeys();
    return Keys;
}

bool IsMaterialRuleField(std::string_view Key) {
    return std::ranges::contains(MaterialRuleFieldKeys(), Key);
}

bool ParseMaterialPartRole(std::string_view Name, MaterialPartRole& OutRole) noexcept {
    for (const auto& [RoleName, Role] : PartRoleNames) {
        if (EqualsIgnoreCase(Name, RoleName)) {
            OutRole = Role;
            return true;
        }
    }
    return false;
}

const char* MaterialPartRoleName(MaterialPartRole Role) noexcept {
    for (const auto& [RoleName, Value] : PartRoleNames) {
        if (Value == Role) {
            return RoleName.data();
        }
    }
    return "None";
}

core::Result<MaterialBinaryDescription> ApplyMaterialRuleFields(
    const core::Json& Rule,
    const MaterialBinaryDescription& Description,
    std::string_view ErrorPath
) {
    core::JsonObjectReader Reader(Rule, std::string(ErrorPath), core::JsonObjectReader::UnknownKeys::Allow);
    MaterialBinaryDescription Next = Description;

    ReadPbrFields(Reader, Next);
    std::optional<std::string> ShadingModelName;
    Reader.Read("shading_model", ShadingModelName);
    if (ShadingModelName) {
        const std::string_view Name = EqualsIgnoreCase(*ShadingModelName, "pbr") ? std::string_view{"LitPbr"}
                                                                                 : std::string_view{*ShadingModelName};
        const auto Model = std::ranges::find_if(ShadingModelNames, [Name](const auto& Entry) {
            return EqualsIgnoreCase(Name, Entry.first);
        });
        if (Model == ShadingModelNames.end()) {
            Reader.Fail("shading_model", "must be LitPbr, Unlit or Toon");
        } else {
            Next.ShadingModel = Model->second;
        }
    }
    std::optional<std::string> RoleName;
    Reader.Read("role", RoleName);
    if (RoleName && !ParseMaterialPartRole(*RoleName, Next.PartRole)) {
        Reader.Fail("role", "must be one of None, Face, Skin, Hair, Eye, Brow, Cloth, Metal");
    }

    const auto ReadFlag = [&Reader, &Next](std::string_view Key, u32 Flag, bool FlagWhenTrue) {
        std::optional<bool> Enabled;
        Reader.Read(Key, Enabled);
        if (Enabled) {
            Next.ToonFlags = (*Enabled == FlagWhenTrue) ? (Next.ToonFlags | Flag) : (Next.ToonFlags & ~Flag);
        }
    };
    ReadFlag("outline", MaterialToonFlags::DisableOutline, false);
    ReadFlag("see_through", MaterialToonFlags::DisableSeeThrough, false);
    ReadFlag("eye_parallax", MaterialToonFlags::EyeParallax, true);
    ReadFlag("fabric_sheen", MaterialToonFlags::FabricSheen, true);
    ReadFlag("face_feature_map", MaterialToonFlags::FaceFeatureMap, true);

    ReadNumbers(Reader, "custom_params", Next.CustomParams);
    ReadNumbers(Reader, "toon_params", Next.ToonParams);
    if (ReadNumbers(Reader, "shade_color", std::span<f32>(Next.ShadeColorFactor.data(), 3u))) {
        Next.ToonFlags |= MaterialToonFlags::HasShadeColor;
    }
    ReadNumbers(Reader, "outline_color", Next.OutlineColor);
    std::optional<f32> Ior;
    Reader.Read("ior", Ior);
    if (Ior) {
        if (*Ior != 0.0f && !(*Ior >= 1.0f)) {
            Reader.Fail("ior", "must be 0 or at least 1");
        } else {
            Next.Ior = *Ior;
        }
    }
    Reader.Read("specular_factor", Next.SpecularFactor);
    ReadNumbers(Reader, "specular_color", Next.SpecularColorFactor);
    std::array<f32, 2> Clearcoat{Next.ClearcoatFactor, Next.ClearcoatRoughnessFactor};
    if (ReadNumbers(Reader, "clearcoat", Clearcoat)) {
        Next.ClearcoatFactor = Clearcoat[0];
        Next.ClearcoatRoughnessFactor = Clearcoat[1];
    }
    std::optional<f32> DetailUvScale;
    Reader.Read("detail_uv_scale", DetailUvScale);
    if (DetailUvScale) {
        if (!(*DetailUvScale > 0.0f)) {
            Reader.Fail("detail_uv_scale", "must be greater than 0");
        } else {
            Next.DetailUvScale = *DetailUvScale;
        }
    }
    Reader.Read("detail_normal_scale", Next.DetailNormalScale);

    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Next;
}

core::Json DescribeMaterialRuleFields(const MaterialBinaryDescription& Description) {
    const MaterialLook Look = ReadMaterialLook(Description);
    core::Json Out = core::Json::MakeObject();
    for (const core::FieldDescriptor& Field : MaterialLook::DescribeType().Fields) {
        Out[Field.JsonKey] = Field.ReadJson(&Look, core::FieldFilter::All);
    }
    if ((Description.ToonFlags & MaterialToonFlags::HasShadeColor) == 0u) {
        Out.Erase("shade_color");
    }
    return Out;
}

}  // namespace plana::asset
