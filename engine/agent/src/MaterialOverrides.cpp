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

core::Result<core::Json> InspectMaterials(runtime::Runtime& TargetRuntime, std::string_view Target) {
    if (Target.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "material target must be a material path (<model>/mat_<n>) or a cooked model name"
        );
    }
    asset::AssetManager& Assets = TargetRuntime.GetAssetManager();
    const std::shared_ptr<const render::MaterialOverrideMap> Current = TargetRuntime.GetMaterialOverrides();
    core::Json Materials = core::Json::MakeArray();
    for (const std::string& Path : ResolveMaterialTargets(Assets, Target)) {
        asset::MaterialBinaryDescription Cooked{};
        std::string SourceName;
        if (!LoadCookedMaterial(Assets, Path, Cooked, SourceName)) {
            return core::Fail(
                core::ErrorCode::NotFound,
                "material '" + Path + "' not found (expected <model>/mat_<n> or a cooked model name)"
            );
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
    return core::Json{{"materials", std::move(Materials)}};
}

core::Result<core::Json> PatchMaterial(
    runtime::Runtime& TargetRuntime,
    std::string_view MaterialPath,
    const core::Json& Fields
) {
    if (!Fields.IsObject() || Fields.IsEmpty()) {
        return core::Fail(core::ErrorCode::InvalidData, "material_patch fields must be a non-empty JSON object");
    }
    for (const auto& [Key, Value] : Fields.Members()) {
        if (!asset::IsMaterialRuleField(Key)) {
            std::string Message = "unknown material field '" + Key + "' (fields:";
            for (const std::string_view Field : asset::MaterialRuleFieldKeys()) {
                Message += ' ';
                Message += Field;
            }
            Message += "; textures need a recook)";
            return core::Fail(core::ErrorCode::InvalidData, std::move(Message));
        }
    }

    asset::MaterialBinaryDescription Cooked{};
    std::string SourceName;
    if (!LoadCookedMaterial(TargetRuntime.GetAssetManager(), MaterialPath, Cooked, SourceName)) {
        return core::Fail(
            core::ErrorCode::NotFound,
            "material '" + std::string(MaterialPath) + "' not found (expected <model>/mat_<n>)"
        );
    }

    const std::shared_ptr<const render::MaterialOverrideMap> Current = TargetRuntime.GetMaterialOverrides();
    auto Next = Current ? std::make_shared<render::MaterialOverrideMap>(*Current)
                        : std::make_shared<render::MaterialOverrideMap>();
    const auto Existing = Next->find(MaterialPath);
    core::Result<asset::MaterialBinaryDescription> PatchedResult =
        asset::ApplyMaterialRuleFields(Fields, (Existing != Next->end()) ? Existing->second : Cooked);
    if (!PatchedResult) {
        return core::Fail(std::move(PatchedResult).error());
    }
    const asset::MaterialBinaryDescription& Patched = *PatchedResult;
    (*Next)[std::string(MaterialPath)] = Patched;
    TargetRuntime.SetMaterialOverrides(std::move(Next));

    const core::Json CookedFields = asset::DescribeMaterialRuleFields(Cooked);
    const core::Json Values = asset::DescribeMaterialRuleFields(Patched);
    return core::Json{
        {"path", std::string(MaterialPath)},
        {"source_name", SourceName},
        {"values", Values},
        {"cook_json_rule", MakeCookJsonRule(SourceName, CookedFields, Values)},
    };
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

core::Result<void> RestoreMaterialOverrides(runtime::Runtime& TargetRuntime, const core::Json& Overrides) {
    (void)ResetMaterialOverrides(TargetRuntime, {});
    if (!Overrides.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "material overrides must be a JSON object");
    }
    // Restores every material it can and reports all that failed.
    std::string Failures;
    core::ErrorCode FirstCode = core::ErrorCode::Internal;
    for (const auto& [Path, Values] : Overrides.Members()) {
        if (const core::Result<core::Json> Patched = PatchMaterial(TargetRuntime, Path, Values); !Patched) {
            if (Failures.empty()) {
                FirstCode = Patched.error().Code;
            }
            Failures += (Failures.empty() ? "" : "; ") + Patched.error().Message;
        }
    }
    if (!Failures.empty()) {
        return core::Fail(FirstCode, std::move(Failures));
    }
    return {};
}

}  // namespace plana::agent
