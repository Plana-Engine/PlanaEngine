// Agent scene tools: scene_load/save/reload/clear, tuning_inspect/patch and material_inspect/patch/reset.

#include <string>
#include <string_view>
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

bool AgentDispatcher::HandleSceneLoad(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    if (!Params.Contains("path") || !Params["path"].IsString()) {
        OutError = "missing string parameter 'path'";
        return false;
    }
    const auto& Path = *Params["path"].AsString();
    if (ResolveAgentReadPath(TargetRuntime, Path, OutError).empty()) {
        return false;
    }
    if (!TargetRuntime.LoadScene(Path, OutError)) {
        return false;
    }
    PLANA_LOG_INFO(Agent, "Loaded scene '{}' (alive={})", Path, TargetRuntime.GetWorld().GetAliveEntityCount());
    OutResult = core::Json{
        {"loaded", true},
        {"path", Path},
        {"scene_name", TargetRuntime.GetWorld().GetSceneName()},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
    return true;
}

bool AgentDispatcher::HandleSceneSave(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    if (!Params.Contains("path") || !Params["path"].IsString()) {
        OutError = "missing string parameter 'path'";
        return false;
    }
    const auto& Path = *Params["path"].AsString();
    const std::string PhysicalPath = ResolveAgentWritePath(TargetRuntime, Path, OutError);
    if (PhysicalPath.empty()) {
        return false;
    }
    const usize EditedEntities = TargetRuntime.GetSceneEdits().GetEntityCount();
    if (UndoJournal != nullptr) {
        // Prefab files the save will write (edits inside instances) can be put back by undo; the scene file cannot.
        world::SceneEditSet Preview = TargetRuntime.GetSceneEdits();
        std::vector<world::PrefabPatchBack> Planned;
        std::string PreviewError;
        if (world::TakePrefabPatchBacks(
                TargetRuntime.GetWorld(),
                TargetRuntime.GetVfs(),
                Preview,
                Planned,
                PreviewError
            )) {
            for (const world::PrefabPatchBack& Patch : Planned) {
                UndoJournal->BeforePrefabFileWrite(
                    TargetRuntime.GetVfs().ResolveMountedWritePath(Patch.Prefab.GetPath())
                );
            }
        }
    }
    std::vector<core::Uuid> Skipped;
    std::vector<world::PrefabPatchBack> Prefabs;
    if (!TargetRuntime.SaveScene(Path, OutError, &Skipped, &Prefabs)) {
        return false;
    }
    core::Json PrefabsJson = core::Json::MakeArray();
    for (const world::PrefabPatchBack& Patch : Prefabs) {
        PrefabsJson.PushBack(core::Json{{"path", Patch.Prefab.GetPath()}, {"live_instances", Patch.InstanceCount}});
    }
    core::Json SkippedJson = core::Json::MakeArray();
    for (const core::Uuid& Id : Skipped) {
        SkippedJson.PushBack(Id.ToString());
    }
    OutResult = core::Json{
        {"saved", true},
        {"path", PhysicalPath},
        {"edited_entities", EditedEntities},
        {"skipped_uuids", std::move(SkippedJson)},
        {"prefabs", std::move(PrefabsJson)},
    };
    return true;
}

bool AgentDispatcher::HandleSceneReload(const core::Json& /*Params*/, core::Json& OutResult, std::string& OutError) {
    // Copy: LoadScene replaces the loaded path it is read from.
    const std::string Path = TargetRuntime.GetLoadedScenePath();
    if (Path.empty()) {
        OutError = "no scene file is loaded (scene_clear leaves none); use scene_load with a path";
        return false;
    }
    const usize DiscardedEdits = TargetRuntime.GetSceneEdits().GetEntityCount();
    if (!TargetRuntime.LoadScene(Path, OutError)) {
        return false;
    }
    PLANA_LOG_INFO(Agent, "Reloaded scene '{}' (alive={})", Path, TargetRuntime.GetWorld().GetAliveEntityCount());
    OutResult = core::Json{
        {"reloaded", true},
        {"path", Path},
        {"scene_name", TargetRuntime.GetWorld().GetSceneName()},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
        {"discarded_edited_entities", DiscardedEdits},
    };
    return true;
}

bool AgentDispatcher::HandleSceneClear(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    std::string NewName;
    if (!ReadOptionalString(Params, "scene_name", "empty", NewName, OutError)) {
        return false;
    }
    TargetRuntime.ClearWorldScene(NewName);
    OutResult = core::Json{
        {"cleared", true},
        {"scene_name", NewName},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
    return true;
}

bool AgentDispatcher::HandleTuningGet(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    std::string Domain = "all";
    if (!ReadOptionalString(Params, "domain", "all", Domain, OutError)) {
        return false;
    }
    return TargetRuntime.GetTuningDomainRegistry().InspectDomain(Domain, OutResult, OutError);
}

bool AgentDispatcher::HandleTuningPatch(const core::Json& Params, core::Json& OutResult, std::string& OutError) {
    // The tool schema already refused other keys, non-string 'domain' / 'profile' and a missing 'domain' or a missing
    // or non-object 'patch'.
    const std::string Domain = *Params["domain"].AsString();
    const std::string ProfileName = Params.StringOr("profile");
    if (UndoJournal != nullptr) {
        UndoJournal->BeforeTuningPatch(TargetRuntime, Domain);
    }
    return TargetRuntime.GetTuningDomainRegistry()
        .PatchDomain(Domain, Params["patch"], ProfileName, OutResult, OutError);
}

bool AgentDispatcher::HandleMaterial(
    std::string_view Action,
    const core::Json& Params,
    core::Json& OutResult,
    std::string& OutError
) {
    if (Action == "inspect") {
        std::string Target;
        if (!ReadOptionalString(Params, "target", {}, Target, OutError)) {
            return false;
        }
        return InspectMaterials(TargetRuntime, Target, OutResult, OutError);
    }
    std::string Path;
    if (!ReadOptionalString(Params, "path", {}, Path, OutError)) {
        return false;
    }
    if (UndoJournal != nullptr) {
        UndoJournal->BeforeMaterialChange(TargetRuntime);
    }
    if (Action == "reset") {
        OutResult = core::Json{{"reset", ResetMaterialOverrides(TargetRuntime, Path)}};
        return true;
    }
    if (Path.empty()) {
        OutError = "material_patch needs path (<model>/mat_<n>, from material_inspect)";
        return false;
    }
    if (!Params.Contains("fields")) {
        OutError = "material_patch needs fields (an object of .cook.json material keys)";
        return false;
    }
    return PatchMaterial(TargetRuntime, Path, Params["fields"], OutResult, OutError);
}

}  // namespace plana::agent
