#include "plana/agent/MaterialOverrides.h"

#include <algorithm>
#include <array>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/asset/AssetManager.h"
#include "plana/asset/MaterialRule.h"
#include "plana/core/AsciiText.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

namespace {

[[nodiscard]] bool LoadCookedMaterial(
    asset::AssetManager& Assets,
    std::string_view MaterialPath,
    asset::MaterialBinaryDescription& OutDescription,
    std::string& OutSourceName
) {
    const asset::MaterialLease Lease = Assets.LoadMaterialSync(MaterialPath);
    const asset::MaterialAssetPtr Material = Assets.GetMaterial(Lease.Get());
    if (Material) {
        OutDescription = Material->Description;
        OutSourceName = Material->SourceName;
    }
    return Material != nullptr;
}

[[nodiscard]] std::vector<std::string> ResolveMaterialTargets(asset::AssetManager& Assets, std::string_view Target) {
    std::vector<std::string> Paths;
    const asset::CookedModelEntry* Model = Assets.FindCookedModel(Target);
    if (Model == nullptr) {
        Paths.emplace_back(Target);
        return Paths;
    }
    for (const asset::CookedModelNodeDescription& Node : Model->Nodes) {
        if (Node.MeshLogicalPath.empty()) {
            continue;
        }
        const asset::MeshLease Lease = Assets.LoadMeshSync(Node.MeshLogicalPath);
        if (const asset::MeshAssetPtr Mesh = Assets.GetMesh(Lease.Get())) {
            for (const std::string& Path : Mesh->MaterialSlotPaths) {
                if (!Path.empty() && std::ranges::find(Paths, Path) == Paths.end()) {
                    Paths.push_back(Path);
                }
            }
        }
    }
    return Paths;
}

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

struct MaterialSource {
    std::string File;
    bool Instance = false;
};

[[nodiscard]] std::optional<MaterialSource> FindMaterialSource(runtime::Runtime& TargetRuntime, std::string_view Path) {
    platform::VirtualFileSystem& Vfs = TargetRuntime.GetVfs();
    if (std::string Instance = std::format("{}.material.json", Path); Vfs.Exists(Instance)) {
        return MaterialSource{.File = std::move(Instance), .Instance = true};
    }
    const usize Slash = Path.find_last_of('/');
    if (Slash == std::string_view::npos) {
        return std::nullopt;
    }
    const std::string_view Model = Path.substr(0, Slash);
    if (TargetRuntime.GetAssetManager().FindCookedModel(Model) == nullptr) {
        return std::nullopt;
    }
    const std::string_view Name = Model.substr(Model.find_last_of('/') + 1u);
    for (const std::string_view Extension : std::array<std::string_view, 3>{".gltf", ".glb", ".vrm"}) {
        for (std::string File :
             {std::format("{}{}", Model, Extension), std::format("{}/{}{}", Model, Name, Extension)}) {
            if (Vfs.Exists(File)) {
                return MaterialSource{.File = std::move(File)};
            }
        }
    }
    return std::nullopt;
}

[[nodiscard]] core::Result<core::Json> ReadJsonObjectFile(platform::VirtualFileSystem& Vfs, const std::string& File) {
    if (!Vfs.Exists(File)) {
        return core::Json::MakeObject();
    }
    core::Result<core::Json> Parsed = Vfs.ReadJson(File);
    if (Parsed && !Parsed->IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not a JSON object", File));
    }
    return Parsed;
}

// The rule to write this material's values into: its last `name` rule. None when a `match` rule comes after it, which
// can cover this material and others too.
[[nodiscard]] std::optional<usize> FindOwnLastRule(const core::Json& Rules, std::string_view SourceName) {
    const std::string LowerName = core::ToLowerAscii(SourceName);
    for (usize Index = Rules.Size(); Index-- > 0;) {
        const std::string* const RuleName = Rules[Index]["name"].AsString();
        if (RuleName == nullptr) {
            return std::nullopt;
        }
        if (core::ToLowerAscii(*RuleName) == LowerName) {
            return Index;
        }
    }
    return std::nullopt;
}

// Later rules win, so the values go into this material's own last rule or into a new one at the end. Rules that other
// materials use stay as they are.
[[nodiscard]] core::Result<core::Json> PlaceMaterialRule(
    core::Json Sidecar,
    const std::string& SourceName,
    const core::Json& Changed,
    const core::Json& Values
) {
    core::Json Rules = Sidecar.Contains("materials") ? Sidecar["materials"] : core::Json::MakeArray();
    if (!Rules.IsArray()) {
        return core::Fail(core::ErrorCode::InvalidData, "the cook.json \"materials\" must be a list of rules");
    }
    std::optional<usize> Own = FindOwnLastRule(Rules, SourceName);
    if (!Own.has_value()) {
        Own = Rules.Size();
        Rules.PushBack({{"name", SourceName}});
    }
    core::Json& Rule = Rules[*Own];
    for (const auto& [Key, Value] : Values.Members()) {
        if (Rule.Contains(Key) || Changed.Contains(Key)) {
            Rule[Key] = Value;
        }
    }
    Sidecar["materials"] = std::move(Rules);
    return Sidecar;
}

}  // namespace

core::Result<core::Json> SaveMaterial(runtime::Runtime& TargetRuntime, std::string_view MaterialPath) {
    const std::shared_ptr<const render::MaterialOverrideMap> Current = TargetRuntime.GetMaterialOverrides();
    if (!Current || !Current->contains(MaterialPath)) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("material '{}' has no live changes to save (material_patch it first)", MaterialPath)
        );
    }
    asset::MaterialBinaryDescription Cooked{};
    std::string SourceName;
    if (!LoadCookedMaterial(TargetRuntime.GetAssetManager(), MaterialPath, Cooked, SourceName)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("material '{}' not found", MaterialPath));
    }
    const std::optional<MaterialSource> Source = FindMaterialSource(TargetRuntime, MaterialPath);
    if (!Source.has_value()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("the file material '{}' is cooked from is not in the content folders", MaterialPath)
        );
    }
    if (!Source->Instance && SourceName.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("material '{}' has no glTF name for a .cook.json rule to match", MaterialPath)
        );
    }
    const core::Json Values = asset::DescribeMaterialRuleFields(Current->find(MaterialPath)->second);
    core::Json Changed = MakeCookJsonRule(SourceName, asset::DescribeMaterialRuleFields(Cooked), Values);
    Changed.Erase("name");

    platform::VirtualFileSystem& Vfs = TargetRuntime.GetVfs();
    const std::string File =
        Source->Instance ? Source->File : Source->File.substr(0, Source->File.find_last_of('.')) + ".cook.json";
    core::Result<core::Json> Document = ReadJsonObjectFile(Vfs, File);
    if (!Document) {
        return core::Fail(std::move(Document).error());
    }
    if (Source->Instance) {
        for (const auto& [Key, Value] : Changed.Members()) {
            (*Document)[Key] = Value;
        }
    } else {
        Document = PlaceMaterialRule(*std::move(Document), SourceName, Changed, Values);
        if (!Document) {
            return core::Fail(std::move(Document).error().WithContext(File));
        }
    }
    if (core::Result<void> Written = Vfs.WriteTextAtomic(File, core::ToCanonicalJsonText(*Document)); !Written) {
        return core::Fail(std::move(Written).error());
    }
    return core::Json{{"path", std::string(MaterialPath)}, {"file", File}, {"saved", std::move(Changed)}};
}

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

core::Json DescribeMaterialLook(runtime::Runtime& TargetRuntime, std::string_view MaterialPath) {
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
    runtime::Runtime& TargetRuntime,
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
    if (Look == asset::DescribeMaterialRuleFields(Cooked)) {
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

}  // namespace plana::agent
