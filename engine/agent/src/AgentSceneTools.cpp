// Agent scene tools: scene_load/save/reload/clear, tuning_patch and material_inspect/patch/reset.

#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/MaterialOverrides.h"
#include "plana/core/Log.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::agent {

const core::TypeDescriptor& SceneLoadParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SceneLoadParams>()
                                                       .Field("Path", &SceneLoadParams::Path)
                                                       .Required()
                                                       .Describe("Logical VFS path of the .scene.json file")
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
    return core::Json{
        {"loaded", true},
        {"path", Path},
        {"scene_name", TargetRuntime.GetWorld().GetSceneName()},
        {"alive_entities", TargetRuntime.GetWorld().GetAliveEntityCount()},
    };
}

core::Result<core::Json> EditorCommandRegistry::HandleSceneSave(const SceneSaveParams& Params) {
    const std::string Path = Params.Path.empty() ? TargetRuntime.GetLoadedScenePath() : Params.Path;
    if (Path.empty()) {
        return core::Fail(core::ErrorCode::Refused, "no scene file is loaded; pass the 'path' to save it to");
    }
    // The loaded file may lie outside the mounts (opened by path at start); any other path must name a mount.
    core::Result<std::string> PhysicalPath = Params.Path.empty()
        ? core::Result<std::string>(TargetRuntime.GetVfs().ResolveWritePath(Path))
        : ResolveAgentWritePath(TargetRuntime, Path);
    if (!PhysicalPath) {
        return core::Fail(std::move(PhysicalPath).error());
    }
    const usize EditedEntities = TargetRuntime.GetSceneEdits().GetEntityCount();
    // Saving is not an edit of its own: only a step that is still open (an AI reply) also takes back the prefab files
    // it saved.
    if (UndoStep* const Step = Undo.TryGetOpenStep(*RunningSource)) {
        world::SceneEditSet Preview = TargetRuntime.GetSceneEdits();
        if (const core::Result<std::vector<world::PrefabPatchBack>> Planned =
                world::TakePrefabPatchBacks(TargetRuntime.GetWorld(), TargetRuntime.GetVfs(), Preview)) {
            for (const world::PrefabPatchBack& Patch : *Planned) {
                Step->BeforePrefabFileWrite(TargetRuntime.GetVfs().ResolveMountedWritePath(Patch.Prefab.GetPath()));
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

core::Result<core::Json> EditorCommandRegistry::HandleSceneReload(const SceneReloadParams& /*Params*/) {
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

core::Result<core::Json> EditorCommandRegistry::HandleTuningPatch(const TuningPatchParams& Params) {
    const std::string& Domain = Params.Domain;
    const core::Json Before = world::TuningFileJson(TargetRuntime.GetWorld(), Domain);
    core::Result<core::Json> Patched = TargetRuntime.PatchTuning(Domain, Params.Patch);
    if (!Patched) {
        return core::Fail(core::ErrorCode::InvalidData, std::move(Patched).error().Message);
    }
    RecordUndoStep().AfterTuningPatch(Domain, Before);
    return Patched;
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

const core::TypeDescriptor& ContentReloadParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ContentReloadParams>().Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleContentReload(const ContentReloadParams& /*Params*/) {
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

core::Result<core::Json> EditorCommandRegistry::HandleMaterialInspect(const MaterialInspectParams& Params) {
    return InspectMaterials(TargetRuntime, Params.Target);
}

core::Result<core::Json> EditorCommandRegistry::HandleMaterialPatch(const MaterialPatchParams& Params) {
    core::Json Before = CaptureMaterialOverrides(TargetRuntime);
    core::Result<core::Json> Patched = PatchMaterial(TargetRuntime, Params.Path, Params.Fields);
    if (Patched) {
        RecordUndoStep().AfterMaterialChange(std::move(Before));
    }
    return Patched;
}

core::Result<core::Json> EditorCommandRegistry::HandleMaterialReset(const MaterialResetParams& Params) {
    core::Json Before = CaptureMaterialOverrides(TargetRuntime);
    const u32 ResetCount = ResetMaterialOverrides(TargetRuntime, Params.Path);
    if (ResetCount > 0u) {
        RecordUndoStep().AfterMaterialChange(std::move(Before));
    }
    return core::Json{{"reset", ResetCount}};
}

core::Result<core::Json> EditorCommandRegistry::HandleMaterialSave(const MaterialSaveParams& Params) {
    return SaveMaterial(TargetRuntime, Params.Path);
}

}  // namespace plana::agent
