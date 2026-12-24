#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "WorldEditor.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/HumanoidBones.h"
#include "plana/agent/MaterialOverrides.h"
#include "plana/core/Log.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/ContentCheck.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

[[nodiscard]] core::Result<std::vector<core::Uuid>> ReadChangedEntities(
    const world::SceneEditSet& SceneEdits,
    const std::vector<std::string>& Texts
) {
    std::vector<core::Uuid> Ids;
    for (const std::string& Text : Texts) {
        const std::optional<core::Uuid> Id = core::Uuid::Parse(Text);
        if (!Id.has_value() || SceneEdits.FindEntityEdits(*Id) == nullptr) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("entity '{}' has no unsaved change; scene_changes lists those that do", Text)
            );
        }
        Ids.push_back(*Id);
    }
    return Ids;
}

[[nodiscard]] core::Json ListUuids(const std::vector<core::Uuid>& Ids) {
    core::Json List = core::Json::MakeArray();
    for (const core::Uuid& Id : Ids) {
        List.PushBack(Id.ToString());
    }
    return List;
}

}  // namespace

const core::TypeDescriptor& SceneLoadParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SceneLoadParams>()
            .Field("Path", &SceneLoadParams::Path)
            .Required()
            .Describe("Logical VFS path of the .scene.json, .prefab.json or .particle.json file")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneSaveParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneSaveParams>()
                                                       .Field("Path", &SceneSaveParams::Path)
                                                       .Describe(
                                                           "Logical VFS path inside a writable mount; empty "
                                                           "saves the loaded scene's own file"
                                                       )
                                                       .Field("Uuids", &SceneSaveParams::Uuids)
                                                       .Describe("Save only these entities' changes; not with path")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneChangesParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneChangesParams>().Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneDiscardParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneDiscardParams>()
                                                       .Field("Uuids", &SceneDiscardParams::Uuids)
                                                       .Required()
                                                       .Describe("The entities, by uuid from scene_changes")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneRecoverParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SceneRecoverParams>()
            .Field("Discard", &SceneRecoverParams::Discard)
            .Describe("Delete the kept edits instead; only when the person asks")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& NavigationBakeParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<NavigationBakeParams>().Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleNavigationBake(const NavigationBakeParams&) {
    const auto Path = TargetRuntime.CookNavigation();
    if (!Path) {
        return core::Fail(Path.error());
    }
    return core::Json{{"path", *Path}};
}

const core::TypeDescriptor& SceneReloadParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneReloadParams>().Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneClearParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneClearParams>()
                                                       .Field("SceneName", &SceneClearParams::SceneName)
                                                       .Describe("Name of the new empty scene")
                                                       .Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleSceneLoad(const SceneLoadParams& Params) {
    const std::string& Path = Params.Path;
    if (core::Result<std::string> Physical = ResolveAgentReadPath(TargetRuntime, Path); !Physical) {
        return core::Fail(std::move(Physical).error());
    }
    if (core::Result<void> Loaded = TargetRuntime.LoadScene(Path); !Loaded) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Loaded).error().Message);
    }
    PLANA_LOG_INFO("Loaded scene '{}' (alive={})", Path, TargetRuntime.GetWorld().GetAliveEntityCount());
    core::Json Response{
        {"loaded", true},
        {"path", Path},
        {"scene_name", TargetRuntime.GetWorld().GetSceneName()},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
    if (const world::EntityId PrefabRoot = TargetRuntime.FindOpenPrefabRoot(); PrefabRoot.IsValid()) {
        Response["prefab_root_uuid"] = TargetRuntime.GetWorld().GetUuid(PrefabRoot).ToString();
    }
    return Response;
}

namespace {

// Saving the scene also writes the prefab files its edited instances come from.
[[nodiscard]] std::vector<std::string> ListPrefabFilesOfSave(
    const runtime::Runtime& TargetRuntime,
    std::span<const core::Uuid> Picked
) {
    const world::SceneEditSet& SceneEdits = TargetRuntime.GetSceneEdits();
    world::SceneEditSet Saved = Picked.empty() ? SceneEdits : world::SceneEditSet{};
    for (const core::Uuid& Id : Picked) {
        Saved.SetEntityEdits(Id, *SceneEdits.FindEntityEdits(Id));
    }
    const core::Result<std::vector<world::PrefabPatchBack>> Planned =
        world::TakePrefabPatchBacks(TargetRuntime.GetWorld(), TargetRuntime.GetVfs(), Saved);
    std::vector<std::string> Paths;
    if (Planned) {
        for (const world::PrefabPatchBack& Patch : *Planned) {
            Paths.push_back(Patch.Prefab.GetPath());
        }
    }
    return Paths;
}

struct EntityEditLine {
    std::string What;
    std::string Component;
    std::string Field;
};

[[nodiscard]] std::vector<EntityEditLine> ListEditLines(const world::SceneEditSet::EntityEdits& Edits) {
    if (Edits.Spawned) {
        return {{.What = "new"}};
    }
    if (Edits.Destroyed) {
        return {{.What = "deleted"}};
    }
    std::vector<EntityEditLine> Lines;
    if (Edits.Header.Contains("name")) {
        Lines.push_back({.What = "name"});
    }
    for (const auto& [Component, Fields] : Edits.ChangedFields) {
        if (Fields.IsEmpty()) {
            Lines.push_back({.What = Component, .Component = Component});
        }
        for (const auto& [Field, Value] : Fields.Members()) {
            Lines.push_back({
                .What = std::format("{}.{}", Component, Field),
                .Component = Component,
                .Field = Field,
            });
        }
    }
    for (const std::string& Component : Edits.RemovedComponents) {
        Lines.push_back({.What = std::format("{} removed", Component), .Component = Component});
    }
    return Lines;
}

}  // namespace

core::Result<core::Json> EditorCommandRegistry::HandleSceneSave(const SceneSaveParams& Params) {
    const std::string Path = Params.Path.empty() ? TargetRuntime.GetLoadedScenePath() : Params.Path;
    if (!Params.Path.empty() && !Params.Uuids.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "'uuids' saves into the loaded scene file; leave out 'path', or leave out 'uuids' to save a whole copy"
        );
    }
    if (Path.empty()) {
        return core::Fail(core::ErrorCode::Refused, "no scene file is loaded; pass the 'path' to save it to");
    }
    core::Result<std::string> PhysicalPath = Params.Path.empty()
        ? core::Result<std::string>(TargetRuntime.GetVfs().ResolveWritePath(Path))
        : ResolveAgentWritePath(TargetRuntime, Path);
    if (!PhysicalPath) {
        return core::Fail(std::move(PhysicalPath).error());
    }
    core::Result<std::vector<core::Uuid>> Picked = ReadChangedEntities(TargetRuntime.GetSceneEdits(), Params.Uuids);
    if (Picked && !Picked->empty()) {
        Picked = TargetRuntime.ListSavedWith(*Picked);
    }
    if (!Picked) {
        return core::Fail(std::move(Picked).error());
    }
    const usize EditedEntities = Picked->empty() ? TargetRuntime.GetSceneEdits().GetEntityCount() : Picked->size();
    UndoStep* const Step = Undo.TryGetOpenStep(*RunningSource);
    std::vector<std::string> PrefabFiles;
    if (Step != nullptr) {
        PrefabFiles = ListPrefabFilesOfSave(TargetRuntime, *Picked);
        for (const std::string& File : PrefabFiles) {
            Step->BeforePrefabFileWrite(TargetRuntime.GetVfs(), File);
        }
    }
    std::vector<core::Uuid> Skipped;
    std::vector<world::PrefabPatchBack> Prefabs;
    core::Result<void> Saved = TargetRuntime.SaveScene(Path, &Skipped, &Prefabs, *Picked);
    if (Step != nullptr) {
        for (const std::string& File : PrefabFiles) {
            Step->AfterPrefabFileWrite(TargetRuntime.GetVfs(), File);
        }
    }
    if (!Saved) {
        return core::Fail(core::ErrorCode::IoFailed, std::move(Saved).error().Message);
    }
    if (!TargetRuntime.FindOpenParticleEffect().empty()) {
        return core::Json{{"saved", true}, {"path", *PhysicalPath}};
    }
    core::Json PrefabsJson = core::Json::MakeArray();
    for (const world::PrefabPatchBack& Patch : Prefabs) {
        PrefabsJson.PushBack(core::Json{{"path", Patch.Prefab.GetPath()}, {"live_instances", Patch.InstanceCount}});
    }
    return core::Json{
        {"saved", true},
        {"path", *PhysicalPath},
        {"edited_entities", EditedEntities},
        {"skipped_uuids", ListUuids(Skipped)},
        {"prefabs", std::move(PrefabsJson)},
    };
}

core::Result<core::Json> EditorCommandRegistry::HandleSceneChanges(const SceneChangesParams&) {
    const world::World& SourceWorld = TargetRuntime.GetWorld();
    core::Json Entities = core::Json::MakeArray();
    for (const auto& [Id, Edits] : TargetRuntime.GetSceneEdits().GetEntityEdits()) {
        core::Json Changes = core::Json::MakeArray();
        for (const EntityEditLine& Line : ListEditLines(Edits)) {
            core::Json Change{{"what", Line.What}};
            if (const EditSource* const Editor = Undo.FindLastEditor(TargetRuntime, Id, Line.Component, Line.Field)) {
                Change["by"] = Editor->GetKind() == EditSource::Kind::Agent ? "agent" : "person";
            }
            Changes.PushBack(std::move(Change));
        }
        const world::EntityId Entity = SourceWorld.FindEntityByUuid(Id);
        const auto* const Name = SourceWorld.TryGet<world::NameComponent>(Entity);
        core::Json Item{
            {"uuid", Id.ToString()},
            {"name", Name != nullptr ? Name->Name : Edits.Header.StringOr("name")},
            {"state",
             Edits.Spawned         ? "new"
                 : Edits.Destroyed ? "deleted"
                                   : "changed"},
            {"changes", std::move(Changes)},
        };
        if (const auto Instance = world::FindPrefabInstanceOf(SourceWorld, Entity)) {
            Item["prefab"] = Instance->Prefab.GetPath();
        }
        Entities.PushBack(std::move(Item));
    }
    return core::Json{{"scene_path", TargetRuntime.GetLoadedScenePath()}, {"entities", std::move(Entities)}};
}

core::Result<core::Json> EditorCommandRegistry::HandleSceneDiscard(
    WorldEditor& Editor,
    const SceneDiscardParams& Params
) {
    const core::Result<std::vector<core::Uuid>> Picked = ReadChangedEntities(Editor.GetSceneEdits(), Params.Uuids);
    if (!Picked) {
        return core::Fail(Picked.error());
    }
    const core::Result<std::vector<core::Uuid>> Discarded = Editor.Discard(*Picked);
    if (!Discarded) {
        return core::Fail(Discarded.error());
    }
    return core::Json{{"discarded_uuids", ListUuids(*Discarded)}};
}

core::Result<core::Json> EditorCommandRegistry::HandleSceneRecover(const SceneRecoverParams& Params) {
    if (!Params.Discard) {
        return UnsavedEdits.RestoreLeftover(TargetRuntime);
    }
    if (!UnsavedEdits.GetLeftover().has_value()) {
        return core::Fail(core::ErrorCode::Refused, "no unsaved edits of a crashed run are waiting");
    }
    UnsavedEdits.DiscardLeftover();
    return core::Json{{"discarded", true}};
}

core::Result<core::Json> EditorCommandRegistry::HandleSceneReload(const SceneReloadParams&) {
    const std::string Path = TargetRuntime.GetLoadedScenePath();
    if (Path.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "no scene file is loaded (scene_clear leaves none); use scene_load with a path"
        );
    }
    const usize DiscardedEdits = TargetRuntime.GetSceneEdits().GetEntityCount();
    if (core::Result<void> Loaded = TargetRuntime.LoadScene(Path); !Loaded) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Loaded).error().Message);
    }
    PLANA_LOG_INFO("Reloaded scene '{}' (alive={})", Path, TargetRuntime.GetWorld().GetAliveEntityCount());
    return core::Json{
        {"reloaded", true},
        {"path", Path},
        {"scene_name", TargetRuntime.GetWorld().GetSceneName()},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
        {"discarded_edited_entities", DiscardedEdits},
    };
}

core::Result<core::Json> EditorCommandRegistry::HandleSceneClear(const SceneClearParams& Params) {
    const std::string& NewName = Params.SceneName;
    TargetRuntime.ClearWorldScene(NewName);
    return core::Json{
        {"cleared", true},
        {"scene_name", NewName},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
}

const core::TypeDescriptor& TuningPatchParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<TuningPatchParams>()
            .Field("Domain", &TuningPatchParams::Domain)
            .Required()
            .Describe("Tuning domain, e.g. render (tone mapper, anti-aliasing, visualization mode)")
            .Field("Patch", &TuningPatchParams::Patch)
            .Required()
            .Describe(R"(Fields to change, e.g. {"tone_mapper": "Aces"})")
            .Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleTuningPatch(
    WorldEditor& Editor,
    const TuningPatchParams& Params
) {
    return Editor.PatchTuning(Params.Domain, Params.Patch);
}

const core::TypeDescriptor& TuningSaveParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<TuningSaveParams>()
                                                       .Field("Domain", &TuningSaveParams::Domain)
                                                       .Required()
                                                       .Describe("Tuning domain, as in tuning_patch")
                                                       .Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleTuningSave(const TuningSaveParams& Params) {
    const world::TuningSlot* const Slot = TargetRuntime.GetWorld().FindTuning(Params.Domain);
    if (Slot == nullptr) {
        return core::Fail(core::ErrorCode::NotFound, std::format("no tuning domain '{}'", Params.Domain));
    }
    const std::string Path = world::TuningConfigPath(*Slot);
    if (core::Result<void> Saved =
            world::SaveTuningFile(TargetRuntime.GetWorld(), Slot->Name, TargetRuntime.GetVfs(), Path);
        !Saved) {
        return core::Fail(std::move(Saved).error());
    }
    return core::Json{{"domain", Params.Domain}, {"path", Path}};
}

const core::TypeDescriptor& ContentCheckParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ContentCheckParams>().Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleContentCheck(const ContentCheckParams&) {
    const runtime::ContentCheck Check = CheckContent();
    core::Json Problems = core::Json::MakeArray();
    for (const runtime::ContentProblem& Problem : Check.Problems) {
        Problems.PushBack(core::Json{{"path", Problem.Path}, {"error", Problem.Message}});
    }
    return core::Json{{"checked_files", Check.CheckedFiles}, {"problems", std::move(Problems)}};
}

const core::TypeDescriptor& ContentReloadParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ContentReloadParams>().Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleContentReload(const ContentReloadParams&) {
    TargetRuntime.RequestFullReload();
    return core::Json{{"requested", true}};
}

const core::TypeDescriptor& MaterialInspectParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<MaterialInspectParams>()
            .Field("Target", &MaterialInspectParams::Target)
            .Required()
            .Describe("A cooked model name or a material path <model>/mat_<n>")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& MaterialPatchParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<MaterialPatchParams>()
                                                       .Field("Path", &MaterialPatchParams::Path)
                                                       .Required()
                                                       .Describe("<model>/mat_<n>, from material_inspect")
                                                       .Field("Fields", &MaterialPatchParams::Fields)
                                                       .Required()
                                                       .Describe("An object of .cook.json material keys")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& MaterialResetParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<MaterialResetParams>()
                                                       .Field("Path", &MaterialResetParams::Path)
                                                       .Describe("One material; empty resets all")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& MaterialSaveParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<MaterialSaveParams>()
                                                       .Field("Path", &MaterialSaveParams::Path)
                                                       .Required()
                                                       .Describe("<model>/mat_<n> or a material instance key")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& HumanoidInspectParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<HumanoidInspectParams>()
                                                       .Field("Model", &HumanoidInspectParams::Model)
                                                       .Required()
                                                       .Describe("A cooked model name, such as game://models/hero")
                                                       .Field("IncludeJoints", &HumanoidInspectParams::IncludeJoints)
                                                       .Describe("Also list every joint of the model")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& HumanoidSaveParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<HumanoidSaveParams>()
            .Field("Model", &HumanoidSaveParams::Model)
            .Required()
            .Describe("A cooked model name, such as game://models/hero")
            .Field("Bones", &HumanoidSaveParams::Bones)
            .Required()
            .Describe(
                "Humanoid bone -> joint of the model, such as {\"leftHand\": \"Paw_L\"}. \"\" says the model has no "
                "such bone, null lets the cooker find it by name again"
            )
            .Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleMaterialInspect(const MaterialInspectParams& Params) {
    return InspectMaterials(TargetRuntime, Params.Target);
}

core::Result<core::Json> EditorCommandRegistry::HandleMaterialPatch(
    WorldEditor& Editor,
    const MaterialPatchParams& Params
) {
    return Editor.PatchMaterial(Params.Path, Params.Fields);
}

core::Result<core::Json> EditorCommandRegistry::HandleMaterialReset(
    WorldEditor& Editor,
    const MaterialResetParams& Params
) {
    return core::Json{{"reset", Editor.ResetMaterials(Params.Path)}};
}

core::Result<core::Json> EditorCommandRegistry::HandleMaterialSave(const MaterialSaveParams& Params) {
    return SaveMaterial(TargetRuntime, Params.Path);
}

core::Result<core::Json> EditorCommandRegistry::HandleHumanoidInspect(const HumanoidInspectParams& Params) {
    return InspectHumanoidBones(TargetRuntime, Params.Model, Params.IncludeJoints);
}

core::Result<core::Json> EditorCommandRegistry::HandleHumanoidSave(const HumanoidSaveParams& Params) {
    return SaveHumanoidBones(TargetRuntime, Params.Model, Params.Bones);
}

}  // namespace plana::agent
