// Agent scene tools: scene_load/save/reload/clear, tuning_patch and material_inspect/patch/reset.

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/agent/MaterialOverrides.h"
#include "plana/core/Log.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

[[nodiscard]] core::Result<void> RequirePath(const std::string& Path) {
    if (Path.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "missing string parameter 'path'");
    }
    return {};
}

}  // namespace

const core::TypeDescriptor& SceneLoadParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneLoadParams>("SceneLoadParams")
                                                       .Field("Path", &SceneLoadParams::Path)
                                                       .Describe("Required. Logical VFS path of the .scene.json file")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneSaveParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneSaveParams>("SceneSaveParams")
                                                       .Field("Path", &SceneSaveParams::Path)
                                                       .Describe("Required. Logical VFS path inside a writable mount")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneReloadParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneReloadParams>("SceneReloadParams").Build();
    return Descriptor;
}

const core::TypeDescriptor& SceneClearParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneClearParams>("SceneClearParams")
                                                       .Field("SceneName", &SceneClearParams::SceneName)
                                                       .Describe("Name of the new empty scene")
                                                       .Build();
    return Descriptor;
}

core::Result<core::Json> AgentDispatcher::HandleSceneLoad(const SceneLoadParams& Params) {
    if (core::Result<void> Required = RequirePath(Params.Path); !Required) {
        return core::Fail(std::move(Required).error());
    }
    const std::string& Path = Params.Path;
    if (core::Result<std::string> Physical = ResolveAgentReadPath(TargetRuntime, Path); !Physical) {
        return core::Fail(std::move(Physical).error());
    }
    if (core::Result<void> Loaded = TargetRuntime.LoadScene(Path); !Loaded) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Loaded).error().Message);
    }
    PLANA_LOG_INFO(Agent, "Loaded scene '{}' (alive={})", Path, TargetRuntime.GetWorld().GetAliveEntityCount());
    return core::Json{
        {"loaded", true},
        {"path", Path},
        {"scene_name", TargetRuntime.GetWorld().GetSceneName()},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
}

core::Result<core::Json> AgentDispatcher::HandleSceneSave(const SceneSaveParams& Params) {
    if (core::Result<void> Required = RequirePath(Params.Path); !Required) {
        return core::Fail(std::move(Required).error());
    }
    const std::string& Path = Params.Path;
    core::Result<std::string> PhysicalPath = ResolveAgentWritePath(TargetRuntime, Path);
    if (!PhysicalPath) {
        return core::Fail(std::move(PhysicalPath).error());
    }
    const usize EditedEntities = TargetRuntime.GetSceneEdits().GetEntityCount();
    if (UndoJournal != nullptr) {
        world::SceneEditSet Preview = TargetRuntime.GetSceneEdits();
        if (const core::Result<std::vector<world::PrefabPatchBack>> Planned =
                world::TakePrefabPatchBacks(TargetRuntime.GetWorld(), TargetRuntime.GetVfs(), Preview)) {
            for (const world::PrefabPatchBack& Patch : *Planned) {
                UndoJournal->BeforePrefabFileWrite(
                    TargetRuntime.GetVfs().ResolveMountedWritePath(Patch.Prefab.GetPath())
                );
            }
        }
    }
    std::vector<core::Uuid> Skipped;
    std::vector<world::PrefabPatchBack> Prefabs;
    if (core::Result<void> Saved = TargetRuntime.SaveScene(Path, &Skipped, &Prefabs); !Saved) {
        return core::Fail(core::ErrorCode::IoFailed, std::move(Saved).error().Message);
    }
    core::Json PrefabsJson = core::Json::MakeArray();
    for (const world::PrefabPatchBack& Patch : Prefabs) {
        PrefabsJson.PushBack(core::Json{{"path", Patch.Prefab.GetPath()}, {"live_instances", Patch.InstanceCount}});
    }
    core::Json SkippedJson = core::Json::MakeArray();
    for (const core::Uuid& Id : Skipped) {
        SkippedJson.PushBack(Id.ToString());
    }
    return core::Json{
        {"saved", true},
        {"path", *PhysicalPath},
        {"edited_entities", EditedEntities},
        {"skipped_uuids", std::move(SkippedJson)},
        {"prefabs", std::move(PrefabsJson)},
    };
}

core::Result<core::Json> AgentDispatcher::HandleSceneReload(const SceneReloadParams& /*Params*/) {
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
    PLANA_LOG_INFO(Agent, "Reloaded scene '{}' (alive={})", Path, TargetRuntime.GetWorld().GetAliveEntityCount());
    return core::Json{
        {"reloaded", true},
        {"path", Path},
        {"scene_name", TargetRuntime.GetWorld().GetSceneName()},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
        {"discarded_edited_entities", DiscardedEdits},
    };
}

core::Result<core::Json> AgentDispatcher::HandleSceneClear(const SceneClearParams& Params) {
    const std::string& NewName = Params.SceneName;
    TargetRuntime.ClearWorldScene(NewName);
    return core::Json{
        {"cleared", true},
        {"scene_name", NewName},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
}

core::Result<core::Json> AgentDispatcher::HandleTuningPatch(const core::Json& Params) {
    const std::string Domain = *Params["domain"].AsString();
    if (UndoJournal != nullptr) {
        UndoJournal->BeforeTuningPatch(TargetRuntime, Domain);
    }
    core::Result<core::Json> Patched = TargetRuntime.PatchTuning(Domain, Params["patch"]);
    if (!Patched) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Patched).error().Message);
    }
    return Patched;
}

core::Result<core::Json> AgentDispatcher::HandleMaterial(std::string_view Action, const core::Json& Params) {
    AgentParamsReader Reader(Params);
    const std::string Target = Action == "inspect" ? Reader.ReadString("target") : std::string{};
    const std::string Path = Action == "inspect" ? std::string{} : Reader.ReadString("path");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (Action == "inspect") {
        return InspectMaterials(TargetRuntime, Target);
    }
    if (UndoJournal != nullptr) {
        UndoJournal->BeforeMaterialChange(TargetRuntime);
    }
    if (Action == "reset") {
        return core::Json{{"reset", ResetMaterialOverrides(TargetRuntime, Path)}};
    }
    if (Path.empty()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "material_patch needs path (<model>/mat_<n>, from material_inspect)"
        );
    }
    if (!Params.Contains("fields")) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "material_patch needs fields (an object of .cook.json material keys)"
        );
    }
    return PatchMaterial(TargetRuntime, Path, Params["fields"]);
}

}  // namespace plana::agent
