#include "plana/asset/MaterialRule.h"

#include <algorithm>
#include <array>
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

constexpr std::array<std::string_view, 15> RuleFieldKeys = {
    "shading_model",
    "role",
    "outline",
    "see_through",
    "eye_parallax",
    "custom_params",
    "toon_params",
    "shade_color",
    "outline_color",
    "ior",
    "specular_factor",
    "specular_color",
    "clearcoat",
    "detail_uv_scale",
    "detail_normal_scale",
};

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

// Reads Key as 1..Out.size() finite numbers into the front of Out; true when Key was present and valid (absent
// leaves Out as it is).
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

std::span<const std::string_view> MaterialRuleFieldKeys() noexcept {
    return RuleFieldKeys;
}

bool IsMaterialRuleField(std::string_view Key) noexcept {
    for (const std::string_view Field : RuleFieldKeys) {
        if (Field == Key) {
            return true;
        }
    }
    return false;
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
    // A rule also holds keys for matching materials ("match"), which are not read here.
    core::JsonObjectReader Reader(Rule, std::string(ErrorPath), core::JsonObjectReader::UnknownKeys::Allow);
    MaterialBinaryDescription Next = Description;

    std::optional<std::string> ShadingModelName;
    Reader.Read("shading_model", ShadingModelName);
    if (ShadingModelName) {
        // "pbr" is the cooker's spelling of LitPbr.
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

    ReadNumbers(Reader, "custom_params", Next.CustomParams);
    ReadNumbers(Reader, "toon_params", Next.ToonParams);
    if (ReadNumbers(Reader, "shade_color", std::span<f32>(Next.ShadeColorFactor.data(), 3u))) {
        Next.ToonFlags |= MaterialToonFlags::HasShadeColor;
    }
    ReadNumbers(Reader, "outline_color", Next.OutlineColor);
    std::optional<f32> Ior;
    Reader.Read("ior", Ior);
    if (Ior) {
        // KHR_materials_ior: 0 is the "infinite IOR" mode, otherwise at least 1.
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

    std::string Error;
    if (!Reader.Finish(Error)) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
    }
    return Next;
}

core::Json DescribeMaterialRuleFields(const MaterialBinaryDescription& Description) {
    const char* ModelName = "LitPbr";
    for (const auto& [Name, Model] : ShadingModelNames) {
        if (Model == Description.ShadingModel) {
            ModelName = Name.data();
        }
    }
    const auto HasFlag = [&Description](u32 Flag) {
        return (Description.ToonFlags & Flag) != 0u;
    };
    core::Json Out{
        {"shading_model", ModelName},
        {"role", MaterialPartRoleName(Description.PartRole)},
        {"outline", !HasFlag(MaterialToonFlags::DisableOutline)},
        {"see_through", !HasFlag(MaterialToonFlags::DisableSeeThrough)},
        {"eye_parallax", HasFlag(MaterialToonFlags::EyeParallax)},
        {"custom_params", Description.CustomParams},
        {"toon_params", Description.ToonParams},
        {"outline_color", Description.OutlineColor},
        {"ior", Description.Ior},
        {"specular_factor", Description.SpecularFactor},
        {"specular_color", Description.SpecularColorFactor},
        {"clearcoat", core::Json::MakeArray({Description.ClearcoatFactor, Description.ClearcoatRoughnessFactor})},
        {"detail_uv_scale", Description.DetailUvScale},
        {"detail_normal_scale", Description.DetailNormalScale},
    };
    // Without the flag the shader shades with the albedo, so an unused shade color is left out.
    if (HasFlag(MaterialToonFlags::HasShadeColor)) {
        Out["shade_color"] = {
            Description.ShadeColorFactor[0],
            Description.ShadeColorFactor[1],
            Description.ShadeColorFactor[2]
        };
    }
    return Out;
}

}  // namespace plana::asset
