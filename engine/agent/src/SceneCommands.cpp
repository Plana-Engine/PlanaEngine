#include <format>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "CommandTargets.h"
#include "EditorCommandGroups.h"
#include "WorldEditor.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/agent/UnsavedEditsFile.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Utf8Text.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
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

struct SceneLoadParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<SceneLoadParams>()
                .Field("Path", &SceneLoadParams::Path)
                .Required()
                .Describe("Logical VFS path of the .scene.json, .prefab.json or .particle.json file")
                .Build();
        return Descriptor;
    }
};

struct SceneSaveParams {
    std::string Path;
    std::vector<std::string> Uuids;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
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
};

struct SceneChangesParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneChangesParams>().Build();
        return Descriptor;
    }
};

struct SceneDiscardParams {
    std::vector<std::string> Uuids;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneDiscardParams>()
                                                           .Field("Uuids", &SceneDiscardParams::Uuids)
                                                           .Required()
                                                           .Describe("The entities, by uuid from scene_changes")
                                                           .Build();
        return Descriptor;
    }
};

struct SceneRecoverParams {
    bool Discard = false;
    bool PutOff = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<SceneRecoverParams>()
                .Field("Discard", &SceneRecoverParams::Discard)
                .Describe("Delete the kept edits instead; only when the person asks")
                .Field("PutOff", &SceneRecoverParams::PutOff)
                .Describe("Keep them for the next start instead and go on without them")
                .Build();
        return Descriptor;
    }
};

struct NavigationBakeParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<NavigationBakeParams>().Build();
        return Descriptor;
    }
};

struct SceneReloadParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneReloadParams>().Build();
        return Descriptor;
    }
};

struct SceneClearParams {
    std::string SceneName = "empty";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneClearParams>()
                                                           .Field("SceneName", &SceneClearParams::SceneName)
                                                           .Describe("Name of the new empty scene")
                                                           .Build();
        return Descriptor;
    }
};

core::Result<core::Json> HandleNavigationBake(EditorCommandRegistry& Commands, const NavigationBakeParams&) {
    const auto Path = Commands.GetRuntime().CookNavigation();
    if (!Path) {
        return core::Fail(Path.error());
    }
    return core::Json{{"path", *Path}};
}

core::Result<core::Json> HandleSceneLoad(EditorCommandRegistry& Commands, const SceneLoadParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    const std::string& Path = Params.Path;
    if (core::Result<std::string> Physical = ResolveAgentReadPath(TargetRuntime, Path); !Physical) {
        return core::Fail(std::move(Physical).error());
    }
    if (core::Result<void> Kept = Commands.CheckNoWorkLost(WorkLostBy::OpeningAnotherScene); !Kept) {
        return core::Fail(std::move(Kept).error());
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

struct EntityEditLine {
    std::string What;
    std::string Component;
    std::string Field;
    core::Json Now;
};

// As text, and only as much of it as fits in a list.
[[nodiscard]] std::string DescribeValue(const core::Json& Value) {
    constexpr usize MaxBytes = 80;
    return core::ShortenUtf8(core::ToCompactJsonText(Value), MaxBytes);
}

[[nodiscard]] core::Json ReadSavedField(const world::World* Saved, const core::Uuid& Id, const EntityEditLine& Line) {
    const world::IComponentPool* const Pool = Saved != nullptr ? Saved->FindPoolByName(Line.Component) : nullptr;
    const world::EntityId InFile = Pool != nullptr ? Saved->FindEntityByUuid(Id) : world::EntityId{};
    return InFile.IsValid() && Pool->Contains(InFile)
        ? Pool->SerializeEntityJson(InFile, core::FieldFilter::Saved).value_or(core::Json())[Line.Field]
        : core::Json();
}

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
                .Now = Value,
            });
        }
    }
    for (const std::string& Component : Edits.RemovedComponents) {
        Lines.push_back({.What = std::format("{} removed", Component), .Component = Component});
    }
    return Lines;
}

core::Result<core::Json> HandleSceneSave(EditorCommandRegistry& Commands, const SceneSaveParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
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
    UndoStep* const Step = Commands.GetUndoStack().TryGetOpenStep(Commands.GetRunningSource());
    std::vector<std::string> PrefabFiles;
    if (Step != nullptr) {
        PrefabFiles = TargetRuntime.ListPrefabFilesOfSave(*Picked);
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
        PrefabsJson.PushBack(
            core::Json{
                {"path", Patch.Prefab.GetPath()},
                {"live_instances", Patch.InstanceCount},
                {"overruled_values", Patch.OverruledCount},
            }
        );
    }
    return core::Json{
        {"saved", true},
        {"path", *PhysicalPath},
        {"edited_entities", EditedEntities},
        {"skipped_uuids", ListUuids(Skipped)},
        {"prefabs", std::move(PrefabsJson)},
    };
}

core::Result<core::Json> HandleSceneChanges(EditorCommandRegistry& Commands, const SceneChangesParams&) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    const world::World& SourceWorld = TargetRuntime.GetWorld();
    const world::World* const Saved = TargetRuntime.FindSavedScene();
    core::Json Entities = core::Json::MakeArray();
    for (const auto& [Id, Edits] : TargetRuntime.GetSceneEdits().GetEntityEdits()) {
        core::Json Changes = core::Json::MakeArray();
        for (const EntityEditLine& Line : ListEditLines(Edits)) {
            core::Json Change{{"what", Line.What}};
            if (const EditSource* const Editor =
                    Commands.GetUndoStack().FindLastEditor(TargetRuntime, Id, Line.Component, Line.Field)) {
                Change["by"] = Editor->GetKind() == EditSource::Kind::Agent ? "agent" : "person";
            }
            if (!Line.Field.empty()) {
                Change["in_file"] = DescribeValue(ReadSavedField(Saved, Id, Line));
                Change["now"] = DescribeValue(Line.Now);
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

core::Result<core::Json> HandleSceneDiscard(WorldEditor& Editor, const SceneDiscardParams& Params) {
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

core::Result<core::Json> HandleSceneRecover(EditorCommandRegistry& Commands, const SceneRecoverParams& Params) {
    UnsavedEditsFile& UnsavedEdits = Commands.GetUnsavedEditsFile();
    if (!Params.Discard && !Params.PutOff) {
        return UnsavedEdits.RestoreLeftover(Commands.GetRuntime());
    }
    if (Params.Discard && Params.PutOff) {
        return core::Fail(core::ErrorCode::InvalidData, "discard and put_off exclude each other");
    }
    if (!UnsavedEdits.GetLeftover().has_value()) {
        return core::Fail(core::ErrorCode::Refused, "no unsaved edits of a crashed run are waiting");
    }
    if (Params.PutOff) {
        UnsavedEdits.PutOffLeftover();
        return core::Json{{"put_off", true}};
    }
    UnsavedEdits.DiscardLeftover();
    return core::Json{{"discarded", true}};
}

core::Result<core::Json> HandleSceneReload(EditorCommandRegistry& Commands, const SceneReloadParams&) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    const std::string Path = TargetRuntime.GetLoadedScenePath();
    if (Path.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "no scene file is loaded (scene_clear leaves none); use scene_load with a path"
        );
    }
    if (core::Result<void> Kept = Commands.CheckNoWorkLost(WorkLostBy::OpeningAnotherScene); !Kept) {
        return core::Fail(std::move(Kept).error());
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

core::Result<core::Json> HandleSceneClear(EditorCommandRegistry& Commands, const SceneClearParams& Params) {
    if (core::Result<void> Kept = Commands.CheckNoWorkLost(WorkLostBy::OpeningAnotherScene); !Kept) {
        return core::Fail(std::move(Kept).error());
    }
    const std::string& NewName = Params.SceneName;
    Commands.GetRuntime().ClearWorldScene(NewName);
    return core::Json{
        {"cleared", true},
        {"scene_name", NewName},
        {"alive_entities", Commands.GetRuntime().GetWorld().GetAliveEntityCount()},
    };
}

}  // namespace

std::vector<EditorCommand> ListSceneCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Control, &HandleSceneLoad>(
            "scene_load",
            "Load a declarative .scene.json file via VFS and watch for hot-reload; it replaces the loaded one and "
            "drops its unsaved edits. 'path' is a "
            "logical VFS path such as 'engine://scenes/<name>.scene.json' or "
            "'game://scenes/<name>.scene.json'. A prefab ('game://prefabs/<name>.prefab.json') opens by itself "
            "on a preview stage (light, floor, camera) that is never saved: its parts are edited with the same "
            "entity commands, entity_spawn adds a part under its root, render_turnaround shows it from every "
            "side, and scene_save writes the prefab for every place that uses it. A particle effect "
            "('engine://particles/<name>.particle.json') opens the same way and plays over and over: particle_patch "
            "changes it, render_record shows how it moves"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleSceneSave>(
            "scene_save",
            "Save the loaded scene (or open prefab) file with the changes made by entity_spawn / entity_patch since it "
            "was loaded (values as they were set; positions the simulation moved are never saved). "
            "'path' is a logical VFS path inside a writable mount such as "
            "'game://scenes/<name>.scene.json'; without it the loaded file is saved, and another path "
            "saves a copy. Edits inside a prefab "
            "instance (entity_patch shows 'prefab_instance') are saved into that prefab file instead, "
            "and every live instance takes them; 'prefabs' lists the files with their instance counts. "
            "'uuids' saves only the changes of those entities (scene_changes lists them) and of the "
            "entities the file needs with them; the rest stay unsaved. "
            "Save only when the user asks or at the end of a headless batch job"
        ),
        MakeCommand<EditorCommandKind::Query, &HandleSceneChanges>(
            "scene_changes",
            "List what scene_save would write: each new, deleted or changed entity, its changed "
            "component.field names and who made each change last (person or agent; left out when that "
            "edit is no longer in edit_history)"
        ),
        MakeCommand<EditorCommandKind::Edit, &HandleSceneDiscard>(
            "scene_discard",
            "Put entities back as the scene file has them and drop their unsaved changes: changed fields "
            "go back, new entities go away, deleted ones return (with what was deleted with them). "
            "scene_changes lists what can be discarded; edit_undo brings the changes back. Discard the "
            "person's changes only when they ask"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleSceneRecover>(
            "scene_recover",
            "After the Editor crashed: open the scene it had and put back the scene, tuning, material "
            "and particle edits that were not saved. They stay unsaved. Replaces the loaded scene and its unsaved "
            "edits. Fails when no such edits are waiting"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleNavigationBake>(
            "navigation_bake",
            "Write the current static navigation mesh to cooked content for reuse on scene load. "
            "Run sim_step first after loading a scene with NavigationSurface."
        ),
        MakeCommand<EditorCommandKind::Control, &HandleSceneReload>(
            "scene_reload",
            "Restart the loaded scene: read its .scene.json file from disk again and reset the "
            "simulation to the file's starting state. Unsaved entity_spawn / entity_patch changes "
            "are discarded (scene_save first to keep them); live tuning_patch values stay. Fails "
            "when no scene file is loaded"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleSceneClear>(
            "scene_clear",
            "Clear all entities and switch to an empty scene"
        ),
    };
}

}  // namespace plana::agent
