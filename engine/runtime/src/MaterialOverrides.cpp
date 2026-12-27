#include "plana/runtime/MaterialOverrides.h"

#include <format>
#include <memory>
#include <utility>

#include "plana/asset/AssetManager.h"
#include "plana/asset/MaterialRule.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"

namespace plana::runtime {

bool LoadCookedMaterial(
    asset::AssetManager& Assets,
    std::string_view MaterialPath,
    asset::MaterialBinaryDescription& OutDescription,
    std::string& OutSourceName
) {
    const asset::MaterialLease Lease = Assets.LoadMaterialSync(MaterialPath);
    const asset::MaterialAssetPtr Material = Assets.TryGetMaterial(Lease.Get());
    if (Material) {
        OutDescription = Material->Description;
        OutSourceName = Material->SourceName;
    }
    return Material != nullptr;
}

u32 ResetMaterialOverrides(Runtime& TargetRuntime, std::string_view MaterialPath) {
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

core::Json CaptureMaterialOverrides(const Runtime& SourceRuntime) {
    const std::shared_ptr<const render::MaterialOverrideMap> Current = SourceRuntime.GetMaterialOverrides();
    core::Json Overrides = core::Json::MakeObject();
    if (Current) {
        for (const auto& [Path, Description] : *Current) {
            Overrides[Path] = asset::DescribeMaterialRuleFields(Description);
        }
    }
    return Overrides;
}

core::Json CaptureUnsavedMaterials(const Runtime& SourceRuntime) {
    const core::Json Overrides = CaptureMaterialOverrides(SourceRuntime);
    core::Json Unsaved = core::Json::MakeObject();
    for (const auto& [Path, Look] : Overrides.Members()) {
        if (SourceRuntime.GetSavedMaterialLook(Path) != Look) {
            Unsaved[Path] = Look;
        }
    }
    return Unsaved;
}

core::Json DescribeMaterialLook(Runtime& TargetRuntime, std::string_view MaterialPath) {
    const std::shared_ptr<const render::MaterialOverrideMap> Current = TargetRuntime.GetMaterialOverrides();
    if (Current && Current->contains(MaterialPath)) {
        return asset::DescribeMaterialRuleFields(Current->find(MaterialPath)->second);
    }
    asset::MaterialBinaryDescription Cooked{};
    std::string SourceName;
    return LoadCookedMaterial(TargetRuntime.GetAssetManager(), MaterialPath, Cooked, SourceName)
        ? asset::DescribeMaterialRuleFields(Cooked)
        : core::Json{};
}

core::Result<void> RestoreMaterialLook(
    Runtime& TargetRuntime,
    std::string_view MaterialPath,
    const core::Json& FieldsBefore
) {
    asset::MaterialBinaryDescription Cooked{};
    std::string SourceName;
    if (!LoadCookedMaterial(TargetRuntime.GetAssetManager(), MaterialPath, Cooked, SourceName)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("material '{}' not found", MaterialPath));
    }
    core::Json Look = DescribeMaterialLook(TargetRuntime, MaterialPath);
    for (const auto& [Field, Value] : FieldsBefore.Members()) {
        if (Value.IsNull()) {
            Look.Erase(Field);
        } else {
            Look[Field] = Value;
        }
    }
    // Until the last save is cooked, the file holds that and not what is cooked.
    if (Look == asset::DescribeMaterialRuleFields(Cooked) &&
        TargetRuntime.GetSavedMaterialLook(MaterialPath).IsNull()) {
        ResetMaterialOverrides(TargetRuntime, MaterialPath);
        return {};
    }
    core::Result<asset::MaterialBinaryDescription> Restored = asset::ApplyMaterialRuleFields(Look, Cooked);
    if (!Restored) {
        return core::Fail(std::move(Restored).error().WithContext(MaterialPath));
    }
    const std::shared_ptr<const render::MaterialOverrideMap> Current = TargetRuntime.GetMaterialOverrides();
    auto Next = Current ? std::make_shared<render::MaterialOverrideMap>(*Current)
                        : std::make_shared<render::MaterialOverrideMap>();
    Next->insert_or_assign(std::string(MaterialPath), *std::move(Restored));
    TargetRuntime.SetMaterialOverrides(std::move(Next));
    return {};
}

std::vector<std::string> RestoreMaterialOverrides(Runtime& TargetRuntime, const core::Json& Overrides) {
    ResetMaterialOverrides(TargetRuntime, {});
    std::vector<std::string> Problems;
    for (const auto& [Path, Look] : Overrides.Members()) {
        if (const core::Result<void> Restored = RestoreMaterialLook(TargetRuntime, Path, Look); !Restored) {
            Problems.push_back(std::format("unsaved changes to material '{}': {}", Path, Restored.error().Message));
        }
    }
    return Problems;
}

}  // namespace plana::runtime
