// Live material look overrides: agent material.get / material.patch / material.reset (see Runtime.h).

#include <algorithm>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "RuntimeImpl.h"
#include "plana/asset/MaterialRule.h"
#include "plana/runtime/Runtime.h"

namespace plana::runtime {

namespace {

// Cooked values and source name of one material, or false when it does not exist.
[[nodiscard]] bool LoadCookedMaterial(
    asset::AssetManager& Assets,
    std::string_view MaterialPath,
    asset::MaterialBinaryDescription& OutDescription,
    std::string& OutSourceName
) {
    const asset::MaterialAssetHandle Handle = Assets.LoadMaterialSync(MaterialPath);
    const asset::MaterialAssetPtr Material = Assets.GetMaterial(Handle);
    if (Material) {
        OutDescription = Material->Description;
        OutSourceName = Material->SourceName;
    }
    Assets.ReleaseMaterial(Handle);
    return Material != nullptr;
}

// Material paths a target names: a cooked model's materials (in first-use order) or the target itself.
[[nodiscard]] std::vector<std::string> ResolveMaterialTargets(asset::AssetManager& Assets, std::string_view Target) {
    std::vector<std::string> Paths;
    const asset::CookedModelEntry* Model = Assets.FindModelPrefab(Target);
    if (Model == nullptr) {
        Paths.emplace_back(Target);
        return Paths;
    }
    for (const asset::CookedModelNodeDescription& Node : Model->Nodes) {
        if (Node.MeshLogicalPath.empty()) {
            continue;
        }
        const asset::MeshAssetHandle Handle = Assets.LoadMeshSync(Node.MeshLogicalPath);
        if (const asset::MeshAssetPtr Mesh = Assets.GetMesh(Handle)) {
            for (const std::string& Path : Mesh->MaterialSlotPaths) {
                if (!Path.empty() && std::ranges::find(Paths, Path) == Paths.end()) {
                    Paths.push_back(Path);
                }
            }
        }
        Assets.ReleaseMesh(Handle);
    }
    return Paths;
}

// The `.cook.json` rule that turns the cooked values into the current ones: only the fields that differ.
[[nodiscard]] nlohmann::json MakeCookJsonRule(
    std::string_view SourceName,
    const nlohmann::json& Cooked,
    const nlohmann::json& Current
) {
    nlohmann::json Rule{{"name", std::string(SourceName)}};
    for (const auto& [Key, Value] : Current.items()) {
        if (!Cooked.contains(Key) || Cooked[Key] != Value) {
            Rule[Key] = Value;
        }
    }
    return Rule;
}

}  // namespace

bool Runtime::InspectMaterials(std::string_view Target, nlohmann::json& OutResult, std::string& OutError) {
    if (Target.empty()) {
        OutError = "material target must be a material path (<model>/mat_<n>) or a cooked model name";
        return false;
    }
    nlohmann::json Materials = nlohmann::json::array();
    for (const std::string& Path : ResolveMaterialTargets(Self->Assets, Target)) {
        asset::MaterialBinaryDescription Cooked{};
        std::string SourceName;
        if (!LoadCookedMaterial(Self->Assets, Path, Cooked, SourceName)) {
            OutError = "material '" + Path + "' not found (expected <model>/mat_<n> or a cooked model name)";
            return false;
        }
        const asset::MaterialBinaryDescription* Override = nullptr;
        if (Self->MaterialOverrides) {
            const auto Found = Self->MaterialOverrides->find(Path);
            Override = (Found != Self->MaterialOverrides->end()) ? &Found->second : nullptr;
        }
        const nlohmann::json CookedFields = asset::DescribeMaterialRuleFields(Cooked);
        nlohmann::json Entry{
            {"path", Path},
            {"source_name", SourceName},
            {"overridden", Override != nullptr},
            {"values", Override != nullptr ? asset::DescribeMaterialRuleFields(*Override) : CookedFields},
        };
        if (Override != nullptr) {
            Entry["cooked"] = CookedFields;
            Entry["cook_json_rule"] = MakeCookJsonRule(SourceName, CookedFields, Entry["values"]);
        }
        Materials.push_back(std::move(Entry));
    }
    OutResult = nlohmann::json{{"materials", std::move(Materials)}};
    return true;
}

bool Runtime::PatchMaterial(
    std::string_view MaterialPath,
    const nlohmann::json& Fields,
    nlohmann::json& OutResult,
    std::string& OutError
) {
    if (!Fields.is_object() || Fields.empty()) {
        OutError = "material.patch fields must be a non-empty JSON object";
        return false;
    }
    for (const auto& [Key, Value] : Fields.items()) {
        if (!asset::IsMaterialRuleField(Key)) {
            OutError = "unknown material field '" + Key +
                "' (fields: shading_model, role, outline, see_through, eye_parallax, custom_params, toon_params, "
                "shade_color, outline_color; textures need a recook)";
            return false;
        }
    }

    asset::MaterialBinaryDescription Cooked{};
    std::string SourceName;
    if (!LoadCookedMaterial(Self->Assets, MaterialPath, Cooked, SourceName)) {
        OutError = "material '" + std::string(MaterialPath) + "' not found (expected <model>/mat_<n>)";
        return false;
    }

    auto Next = Self->MaterialOverrides ? std::make_shared<render::MaterialOverrideMap>(*Self->MaterialOverrides)
                                        : std::make_shared<render::MaterialOverrideMap>();
    const auto Existing = Next->find(MaterialPath);
    asset::MaterialBinaryDescription Patched = (Existing != Next->end()) ? Existing->second : Cooked;
    if (!asset::ApplyMaterialRuleFields(Fields, Patched, OutError)) {
        return false;
    }
    (*Next)[std::string(MaterialPath)] = Patched;
    Self->MaterialOverrides = std::move(Next);

    const nlohmann::json CookedFields = asset::DescribeMaterialRuleFields(Cooked);
    const nlohmann::json Values = asset::DescribeMaterialRuleFields(Patched);
    OutResult = nlohmann::json{
        {"path", std::string(MaterialPath)},
        {"source_name", SourceName},
        {"values", Values},
        {"cook_json_rule", MakeCookJsonRule(SourceName, CookedFields, Values)},
    };
    return true;
}

u32 Runtime::ResetMaterialOverrides(std::string_view MaterialPath) {
    if (!Self->MaterialOverrides || Self->MaterialOverrides->empty()) {
        return 0u;
    }
    if (MaterialPath.empty()) {
        const auto Count = static_cast<u32>(Self->MaterialOverrides->size());
        Self->MaterialOverrides.reset();
        return Count;
    }
    if (!Self->MaterialOverrides->contains(MaterialPath)) {
        return 0u;
    }
    auto Next = std::make_shared<render::MaterialOverrideMap>(*Self->MaterialOverrides);
    Next->erase(Next->find(MaterialPath));
    Self->MaterialOverrides = Next->empty() ? nullptr : std::move(Next);
    return 1u;
}

nlohmann::json Runtime::CaptureMaterialOverrides() const {
    nlohmann::json Overrides = nlohmann::json::object();
    if (Self->MaterialOverrides) {
        for (const auto& [Path, Description] : *Self->MaterialOverrides) {
            Overrides[Path] = asset::DescribeMaterialRuleFields(Description);
        }
    }
    return Overrides;
}

bool Runtime::RestoreMaterialOverrides(const nlohmann::json& Overrides, std::string& OutError) {
    (void)ResetMaterialOverrides({});
    if (!Overrides.is_object()) {
        OutError = "material overrides must be a JSON object";
        return false;
    }
    bool AllRestored = true;
    for (const auto& [Path, Values] : Overrides.items()) {
        nlohmann::json Ignored;
        std::string Error;
        if (!PatchMaterial(Path, Values, Ignored, Error)) {
            OutError += (OutError.empty() ? "" : "; ") + Error;
            AllRestored = false;
        }
    }
    return AllRestored;
}

}  // namespace plana::runtime
