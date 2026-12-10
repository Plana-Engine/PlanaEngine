// Live material look overrides: agent material_inspect / material_patch / material_reset (see MaterialOverrides.h).

#include "plana/agent/MaterialOverrides.h"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/asset/MaterialRule.h"
#include "plana/core/Json.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

namespace {

// Cooked values and source name of one material, or false when it does not exist.
[[nodiscard]] bool LoadCookedMaterial(
    asset::AssetManager& Assets,
    std::string_view MaterialPath,
    asset::MaterialBinaryDescription& OutDescription,
    std::string& OutSourceName
) {
    const asset::MaterialLease Lease = Assets.LoadMaterialSync(MaterialPath);
    const asset::MaterialAssetPtr Material = Assets.GetMaterial(Lease);
    if (Material) {
        OutDescription = Material->Description;
        OutSourceName = Material->SourceName;
    }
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
        const asset::MeshLease Lease = Assets.LoadMeshSync(Node.MeshLogicalPath);
        if (const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease)) {
            for (const std::string& Path : Mesh->MaterialSlotPaths) {
                if (!Path.empty() && std::ranges::find(Paths, Path) == Paths.end()) {
                    Paths.push_back(Path);
                }
            }
        }
    }
    return Paths;
}

// The `.cook.json` rule that turns the cooked values into the current ones: only the fields that differ.
[[nodiscard]] core::Json MakeCookJsonRule(
    std::string_view SourceName,
    const core::Json& Cooked,
    const core::Json& Current
) {
    core::Json Rule{{"name", std::string(SourceName)}};
    for (const auto& [Key, Value] : Current.Members()) {
        if (!Cooked.Contains(Key) || Cooked[Key] != Value) {
            Rule[Key] = Value;
        }
    }
    return Rule;
}

}  // namespace

bool InspectMaterials(
    runtime::Runtime& TargetRuntime,
    std::string_view Target,
    core::Json& OutResult,
    std::string& OutError
) {
    if (Target.empty()) {
        OutError = "material target must be a material path (<model>/mat_<n>) or a cooked model name";
        return false;
    }
    asset::AssetManager& Assets = TargetRuntime.GetAssetManager();
    const std::shared_ptr<const render::MaterialOverrideMap> Current = TargetRuntime.GetMaterialOverrides();
    core::Json Materials = core::Json::MakeArray();
    for (const std::string& Path : ResolveMaterialTargets(Assets, Target)) {
        asset::MaterialBinaryDescription Cooked{};
        std::string SourceName;
        if (!LoadCookedMaterial(Assets, Path, Cooked, SourceName)) {
            OutError = "material '" + Path + "' not found (expected <model>/mat_<n> or a cooked model name)";
            return false;
        }
        const asset::MaterialBinaryDescription* Override = nullptr;
        if (Current) {
            const auto Found = Current->find(Path);
            Override = (Found != Current->end()) ? &Found->second : nullptr;
        }
        const core::Json CookedFields = asset::DescribeMaterialRuleFields(Cooked);
        core::Json Entry{
            {"path", Path},
            {"source_name", SourceName},
            {"overridden", Override != nullptr},
            {"values", Override != nullptr ? asset::DescribeMaterialRuleFields(*Override) : CookedFields},
        };
        if (Override != nullptr) {
            Entry["cooked"] = CookedFields;
            Entry["cook_json_rule"] = MakeCookJsonRule(SourceName, CookedFields, Entry["values"]);
        }
        Materials.PushBack(std::move(Entry));
    }
    OutResult = core::Json{{"materials", std::move(Materials)}};
    return true;
}

bool PatchMaterial(
    runtime::Runtime& TargetRuntime,
    std::string_view MaterialPath,
    const core::Json& Fields,
    core::Json& OutResult,
    std::string& OutError
) {
    if (!Fields.IsObject() || Fields.IsEmpty()) {
        OutError = "material_patch fields must be a non-empty JSON object";
        return false;
    }
    for (const auto& [Key, Value] : Fields.Members()) {
        if (!asset::IsMaterialRuleField(Key)) {
            OutError = "unknown material field '" + Key + "' (fields:";
            for (const std::string_view Field : asset::MaterialRuleFieldKeys()) {
                OutError += ' ';
                OutError += Field;
            }
            OutError += "; textures need a recook)";
            return false;
        }
    }

    asset::MaterialBinaryDescription Cooked{};
    std::string SourceName;
    if (!LoadCookedMaterial(TargetRuntime.GetAssetManager(), MaterialPath, Cooked, SourceName)) {
        OutError = "material '" + std::string(MaterialPath) + "' not found (expected <model>/mat_<n>)";
        return false;
    }

    const std::shared_ptr<const render::MaterialOverrideMap> Current = TargetRuntime.GetMaterialOverrides();
    auto Next = Current ? std::make_shared<render::MaterialOverrideMap>(*Current)
                        : std::make_shared<render::MaterialOverrideMap>();
    const auto Existing = Next->find(MaterialPath);
    core::Result<asset::MaterialBinaryDescription> PatchedResult =
        asset::ApplyMaterialRuleFields(Fields, (Existing != Next->end()) ? Existing->second : Cooked);
    if (!PatchedResult) {
        OutError = std::move(PatchedResult).error().Message;
        return false;
    }
    const asset::MaterialBinaryDescription& Patched = *PatchedResult;
    (*Next)[std::string(MaterialPath)] = Patched;
    TargetRuntime.SetMaterialOverrides(std::move(Next));

    const core::Json CookedFields = asset::DescribeMaterialRuleFields(Cooked);
    const core::Json Values = asset::DescribeMaterialRuleFields(Patched);
    OutResult = core::Json{
        {"path", std::string(MaterialPath)},
        {"source_name", SourceName},
        {"values", Values},
        {"cook_json_rule", MakeCookJsonRule(SourceName, CookedFields, Values)},
    };
    return true;
}

u32 ResetMaterialOverrides(runtime::Runtime& TargetRuntime, std::string_view MaterialPath) {
    const std::shared_ptr<const render::MaterialOverrideMap> Current = TargetRuntime.GetMaterialOverrides();
    if (!Current || Current->empty()) {
        return 0u;
    }
    if (MaterialPath.empty()) {
        const auto Count = static_cast<u32>(Current->size());
        TargetRuntime.SetMaterialOverrides(nullptr);
        return Count;
    }
    if (!Current->contains(MaterialPath)) {
        return 0u;
    }
    auto Next = std::make_shared<render::MaterialOverrideMap>(*Current);
    Next->erase(Next->find(MaterialPath));
    TargetRuntime.SetMaterialOverrides(Next->empty() ? nullptr : std::move(Next));
    return 1u;
}

core::Json CaptureMaterialOverrides(const runtime::Runtime& SourceRuntime) {
    const std::shared_ptr<const render::MaterialOverrideMap> Current = SourceRuntime.GetMaterialOverrides();
    core::Json Overrides = core::Json::MakeObject();
    if (Current) {
        for (const auto& [Path, Description] : *Current) {
            Overrides[Path] = asset::DescribeMaterialRuleFields(Description);
        }
    }
    return Overrides;
}

bool RestoreMaterialOverrides(runtime::Runtime& TargetRuntime, const core::Json& Overrides, std::string& OutError) {
    (void)ResetMaterialOverrides(TargetRuntime, {});
    if (!Overrides.IsObject()) {
        OutError = "material overrides must be a JSON object";
        return false;
    }
    bool AllRestored = true;
    for (const auto& [Path, Values] : Overrides.Members()) {
        core::Json Ignored;
        std::string Error;
        if (!PatchMaterial(TargetRuntime, Path, Values, Ignored, Error)) {
            OutError += (OutError.empty() ? "" : "; ") + Error;
            AllRestored = false;
        }
    }
    return AllRestored;
}

}  // namespace plana::agent
