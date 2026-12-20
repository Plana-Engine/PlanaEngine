#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/agent/EditSource.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::world {
class World;
}

namespace plana::agent {

class EditorCommandRegistry;
class AgentUndoJournal;
struct SceneLoadParams;
struct SceneSaveParams;
struct NavigationBakeParams;
struct SceneReloadParams;
struct SceneClearParams;
struct SimStepParams;
struct SimObserveParams;
struct SimSetSpeedParams;
struct WorldSendRequestParams;
struct WorldReadMessagesParams;
struct LogReadParams;
struct LogSetLevelParams;
struct DebugDrawParams;
struct EngineQuitParams;
struct EngineRebuildRestartParams;
struct RenderCaptureParams;
struct CaptureReadParams;
struct CaptureRestoreParams;
struct PerformanceInspectParams;
struct MaterialInspectParams;
struct MaterialPatchParams;
struct MaterialResetParams;
struct ReplaySaveParams;
struct ReplayPlayParams;
struct ReplayInspectParams;
struct ReplayStopParams;
struct WorldQueryParams;
struct EngineStateParams;
struct EntityTargetParams;
struct EntityLocalToWorldParams;
struct EntitySpawnParams;
struct EntityPatchParams;
struct PrefabSpawnParams;
struct PrefabCreateParams;
struct PrefabThumbnailParams;
struct TuningPatchParams;
struct PlaytestRunParams;

struct RebuildRestartOptions {
    bool Fresh = false;
};

class RebuildRestartSwitch {
public:
    void SetAvailable(bool InAvailable) noexcept {
        Available = InAvailable;
        if (!Available) {
            Requested.reset();
        }
    }
    [[nodiscard]] bool IsAvailable() const noexcept {
        return Available;
    }
    void Request(RebuildRestartOptions Options) noexcept {
        if (Available) {
            Requested = Options;
        }
    }
    [[nodiscard]] std::optional<RebuildRestartOptions> TakeRequest() noexcept {
        return std::exchange(Requested, std::nullopt);
    }

private:
    bool Available = false;
    std::optional<RebuildRestartOptions> Requested;
};

enum class EditorCommandKind : u8 {
    Query,  // Reads only: never changes the world, the simulation, the scene file or any other file.
    Edit,  // Changes the world and is recorded for scene_save (entity_spawn, entity_patch).
    Control,  // Drives the running engine (stepping, timeline, tuning, debug draw, files, reload, quit); never saved
};

[[nodiscard]] const char* EditorCommandKindToString(EditorCommandKind Kind) noexcept;

using EditorCommandHandler = core::Result<core::Json> (*)(EditorCommandRegistry& Commands, const core::Json& Params);

// One engine command. Agents see it as the MCP tool of the same name; the Editor invokes it by that name.
struct EditorCommand {
    EditorCommandKind Kind = EditorCommandKind::Control;
    std::string_view Name;
    EditorCommandHandler Run = nullptr;
    std::string Description;
    core::Json InputSchema;
};

// Every engine command of one Runtime. The process has one registry, and the Editor and every agent entry point
// (AgentDispatcher) run commands through it. Must be used on the Runtime owner thread (e.g. at frame boundaries or in
// headless serve mode).
class EditorCommandRegistry {
public:
    explicit EditorCommandRegistry(runtime::Runtime& InRuntime) noexcept;
    ~EditorCommandRegistry() = default;

    EditorCommandRegistry(const EditorCommandRegistry&) = delete;
    EditorCommandRegistry& operator=(const EditorCommandRegistry&) = delete;

    [[nodiscard]] runtime::Runtime& GetRuntime() const noexcept {
        return TargetRuntime;
    }

    // Valid until a component type is registered.
    [[nodiscard]] const std::vector<EditorCommand>& ListCommands();
    [[nodiscard]] const EditorCommand* FindCommand(std::string_view Name);

    [[nodiscard]] core::Result<core::Json> Invoke(
        std::string_view Name,
        const core::Json& Params,
        const EditSource& Source
    );

    [[nodiscard]] core::Json Inspect() const;

    [[nodiscard]] bool IsQuitRequested() const noexcept {
        return QuitRequested;
    }

    // Journal records the edits RecordedSource makes, nobody else's; nullptr stops recording.
    void SetUndoJournal(AgentUndoJournal* Journal, EditSource RecordedSource) noexcept {
        AttachedJournal = Journal;
        JournalSource = std::move(RecordedSource);
    }

    // The Editor AI chat makes it available while it can carry the restart out.
    [[nodiscard]] RebuildRestartSwitch& GetRebuildRestartSwitch() noexcept {
        return RebuildRestart;
    }

private:
    [[nodiscard]] static std::vector<EditorCommand> BuildCommands(const world::World& SourceWorld);
    // A command whose params are a reflected struct: the struct's schema is the command's InputSchema, and its
    // reflection reads the params (an unknown key or a value out of range is an error).
    template <typename ParamsType, core::Result<core::Json> (EditorCommandRegistry::*Handler)(const ParamsType&)>
    [[nodiscard]] static core::Result<core::Json> CallTyped(EditorCommandRegistry& Commands, const core::Json& Params) {
        core::Result<ParamsType> Typed = core::FieldCodec<ParamsType>::FromJson(Params);
        if (!Typed) {
            return core::Fail(std::move(Typed).error());
        }
        return (Commands.*Handler)(*Typed);
    }
    [[nodiscard]] core::Result<core::Json> NoteSceneReplacedOnSuccess(core::Result<core::Json> Result);
    [[nodiscard]] core::Result<core::Json> HandleEngineQuit(const EngineQuitParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEngineRebuildRestart(const EngineRebuildRestartParams& Params);

    [[nodiscard]] core::Result<core::Json> HandleWorldQuery(const WorldQueryParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEngineState(const EngineStateParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityInspect(const EntityTargetParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityLocalToWorld(const EntityLocalToWorldParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntitySpawn(const EntitySpawnParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityDespawn(const EntityTargetParams& Params);
    [[nodiscard]] core::Result<core::Json> HandlePrefabSpawn(const PrefabSpawnParams& Params);
    [[nodiscard]] core::Result<core::Json> HandlePrefabCreate(const PrefabCreateParams& Params);
    [[nodiscard]] core::Result<core::Json> HandlePrefabThumbnail(const PrefabThumbnailParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityPatch(const EntityPatchParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSimStep(const SimStepParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleRenderCapture(const RenderCaptureParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleCaptureRead(const CaptureReadParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleCaptureRestore(const CaptureRestoreParams& Params);
    [[nodiscard]] core::Result<core::Json> ReadCaptureMetadata(const std::string& Path);
    [[nodiscard]] core::Result<core::Json> HandlePerformanceSnapshot(const PerformanceInspectParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneLoad(const SceneLoadParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneSave(const SceneSaveParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleNavigationBake(const NavigationBakeParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneReload(const SceneReloadParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneClear(const SceneClearParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleTuningPatch(const TuningPatchParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleLogRead(const LogReadParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleWorldSendRequest(const WorldSendRequestParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleWorldReadMessages(const WorldReadMessagesParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleLogSetLevel(const LogSetLevelParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSimSetSpeed(const SimSetSpeedParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleDebugDraw(const DebugDrawParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleMaterialInspect(const MaterialInspectParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleMaterialPatch(const MaterialPatchParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleMaterialReset(const MaterialResetParams& Params);

    [[nodiscard]] core::Result<core::Json> HandleReplaySave(const ReplaySaveParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleReplayPlay(const ReplayPlayParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleReplayInspect(const ReplayInspectParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleReplayStop(const ReplayStopParams& Params);
    [[nodiscard]] core::Result<core::Json> HandlePlaytestRun(const PlaytestRunParams& Params);

    [[nodiscard]] core::Json BuildObservation(const SimObserveParams& Specification);

    runtime::Runtime& TargetRuntime;
    AgentUndoJournal* AttachedJournal = nullptr;
    EditSource JournalSource = EditSource::Human();
    // Set while a command runs: who runs it, and the attached journal if it records that source.
    const EditSource* RunningSource = nullptr;
    AgentUndoJournal* UndoJournal = nullptr;
    u64 CommandsRun = 0;
    u64 CommandsFailed = 0;
    bool QuitRequested = false;
    RebuildRestartSwitch RebuildRestart;
    std::vector<EditorCommand> CachedCommands;
    usize CachedComponentCount = 0;
};

}  // namespace plana::agent
