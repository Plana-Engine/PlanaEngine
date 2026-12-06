#include "plana/asset/MaterialRule.h"

#include <array>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <utility>

#include "plana/core/JsonRead.h"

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

constexpr std::array<std::string_view, 9> RuleFieldKeys = {
    "shading_model",
    "role",
    "outline",
    "see_through",
    "eye_parallax",
    "custom_params",
    "toon_params",
    "shade_color",
    "outline_color",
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

[[nodiscard]] bool ReadNumbers(
    const nlohmann::json& Value,
    std::string_view Key,
    std::span<f32> Out,
    std::string& OutError
) {
    if (!Value.is_array() || Value.empty() || Value.size() > Out.size()) {
        OutError = std::string(Key) + " must be an array of 1.." + std::to_string(Out.size()) + " numbers";
        return false;
    }
    usize Index = 0;
    for (const nlohmann::json& Item : Value) {
        const std::optional<f32> Number = core::JsonAsF32(Item);
        if (!Number) {
            OutError = std::string(Key) + "[" + std::to_string(Index) + "] must be a finite number";
            return false;
        }
        Out[Index++] = *Number;
    }
    return true;
}

[[nodiscard]] bool ReadBool(const nlohmann::json& Value, std::string_view Key, bool& Out, std::string& OutError) {
    const std::optional<bool> Parsed = core::JsonAsBool(Value);
    if (!Parsed) {
        OutError = std::string(Key) + " must be true or false";
        return false;
    }
    Out = *Parsed;
    return true;
}

}  // namespace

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

bool ApplyMaterialRuleFields(
    const nlohmann::json& Rule,
    MaterialBinaryDescription& Description,
    std::string& OutError
) {
    if (!Rule.is_object()) {
        OutError = "material rule must be a JSON object";
        return false;
    }
    MaterialBinaryDescription Next = Description;

    if (const auto It = Rule.find("shading_model"); It != Rule.end()) {
        bool Found = false;
        if (const std::string* NameText = core::JsonAsString(*It)) {
            const std::string& Name = *NameText;
            for (const auto& [ModelName, Model] : ShadingModelNames) {
                // "pbr" is the cooker's historical spelling of LitPbr.
                if (EqualsIgnoreCase(Name, ModelName) || EqualsIgnoreCase(Name, "pbr")) {
                    Next.ShadingModel = EqualsIgnoreCase(Name, "pbr") ? ShadingModelId::LitPbr : Model;
                    Found = true;
                    break;
                }
            }
        }
        if (!Found) {
            OutError = "shading_model must be LitPbr, Unlit or Toon";
            return false;
        }
    }
    if (const auto It = Rule.find("role"); It != Rule.end()) {
        const std::string* RoleName = core::JsonAsString(*It);
        if (RoleName == nullptr || !ParseMaterialPartRole(*RoleName, Next.PartRole)) {
            OutError = "role must be one of None, Face, Skin, Hair, Eye, Brow, Cloth, Metal";
            return false;
        }
    }

    const auto SetFlag = [&Next](u32 Flag, bool Enabled) {
        Next.ToonFlags = Enabled ? (Next.ToonFlags | Flag) : (Next.ToonFlags & ~Flag);
    };
    bool Flag = false;
    if (const auto It = Rule.find("outline"); It != Rule.end()) {
        if (!ReadBool(*It, "outline", Flag, OutError)) {
            return false;
        }
        SetFlag(MaterialToonFlags::DisableOutline, !Flag);
    }
    if (const auto It = Rule.find("see_through"); It != Rule.end()) {
        if (!ReadBool(*It, "see_through", Flag, OutError)) {
            return false;
        }
        SetFlag(MaterialToonFlags::DisableSeeThrough, !Flag);
    }
    if (const auto It = Rule.find("eye_parallax"); It != Rule.end()) {
        if (!ReadBool(*It, "eye_parallax", Flag, OutError)) {
            return false;
        }
        SetFlag(MaterialToonFlags::EyeParallax, Flag);
    }

    if (const auto It = Rule.find("custom_params"); It != Rule.end()) {
        if (!ReadNumbers(*It, "custom_params", Next.CustomParams, OutError)) {
            return false;
        }
    }
    if (const auto It = Rule.find("toon_params"); It != Rule.end()) {
        if (!ReadNumbers(*It, "toon_params", Next.ToonParams, OutError)) {
            return false;
        }
    }
    if (const auto It = Rule.find("shade_color"); It != Rule.end()) {
        if (!ReadNumbers(*It, "shade_color", std::span<f32>(Next.ShadeColorFactor.data(), 3u), OutError)) {
            return false;
        }
        Next.ToonFlags |= MaterialToonFlags::HasShadeColor;
    }
    if (const auto It = Rule.find("outline_color"); It != Rule.end()) {
        if (!ReadNumbers(*It, "outline_color", Next.OutlineColor, OutError)) {
            return false;
        }
    }

    Description = Next;
    return true;
}

nlohmann::json DescribeMaterialRuleFields(const MaterialBinaryDescription& Description) {
    const char* ModelName = "LitPbr";
    for (const auto& [Name, Model] : ShadingModelNames) {
        if (Model == Description.ShadingModel) {
            ModelName = Name.data();
        }
    }
    const auto HasFlag = [&Description](u32 Flag) {
        return (Description.ToonFlags & Flag) != 0u;
    };
    nlohmann::json Out{
        {"shading_model", ModelName},
        {"role", MaterialPartRoleName(Description.PartRole)},
        {"outline", !HasFlag(MaterialToonFlags::DisableOutline)},
        {"see_through", !HasFlag(MaterialToonFlags::DisableSeeThrough)},
        {"eye_parallax", HasFlag(MaterialToonFlags::EyeParallax)},
        {"custom_params", Description.CustomParams},
        {"toon_params", Description.ToonParams},
        {"outline_color", Description.OutlineColor},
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
