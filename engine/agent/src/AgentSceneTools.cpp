// Agent scene tools: scene_load/save/reload/clear, tuning_inspect/patch and material_inspect/patch/reset.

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
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/World.h"

namespace plana::agent {

core::Result<core::Json> AgentDispatcher::HandleSceneLoad(const core::Json& Params) {
    if (!Params.Contains("path") || !Params["path"].IsString()) {
        return core::Fail(core::ErrorCode::InvalidData, "missing string parameter 'path'");
    }
    const auto& Path = *Params["path"].AsString();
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

core::Result<core::Json> AgentDispatcher::HandleSceneSave(const core::Json& Params) {
    if (!Params.Contains("path") || !Params["path"].IsString()) {
        return core::Fail(core::ErrorCode::InvalidData, "missing string parameter 'path'");
    }
    const auto& Path = *Params["path"].AsString();
    core::Result<std::string> PhysicalPath = ResolveAgentWritePath(TargetRuntime, Path);
    if (!PhysicalPath) {
        return core::Fail(std::move(PhysicalPath).error());
    }
    const usize EditedEntities = TargetRuntime.GetSceneEdits().GetEntityCount();
    if (UndoJournal != nullptr) {
        // Prefab files the save will write (edits inside instances) can be put back by undo; the scene file cannot.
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

core::Result<core::Json> AgentDispatcher::HandleSceneReload(const core::Json& /*Params*/) {
    // Copy: LoadScene replaces the loaded path it is read from.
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

core::Result<core::Json> AgentDispatcher::HandleSceneClear(const core::Json& Params) {
    AgentParamsReader Reader(Params);
    const std::string NewName = Reader.ReadString("scene_name", "empty");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    TargetRuntime.ClearWorldScene(NewName);
    return core::Json{
        {"cleared", true},
        {"scene_name", NewName},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
}

core::Result<core::Json> AgentDispatcher::HandleTuningGet(const core::Json& Params) {
    AgentParamsReader Reader(Params);
    const std::string Domain = Reader.ReadString("domain", "all");
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return TargetRuntime.GetTuningDomainRegistry().InspectDomain(Domain);
}

core::Result<core::Json> AgentDispatcher::HandleTuningPatch(const core::Json& Params) {
    // The tool schema already refused other keys, non-string 'domain' / 'profile' and a missing 'domain' or a missing
    // or non-object 'patch'.
    const std::string Domain = *Params["domain"].AsString();
    const std::string ProfileName = Params.StringOr("profile");
    if (UndoJournal != nullptr) {
        UndoJournal->BeforeTuningPatch(TargetRuntime, Domain);
    }
    core::Result<core::Json> Patched =
        TargetRuntime.GetTuningDomainRegistry().PatchDomain(Domain, Params["patch"], ProfileName);
    if (!Patched) {
        // Every refusal reads as bad input to the agent, an unknown domain included.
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
