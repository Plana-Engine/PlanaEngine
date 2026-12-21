#pragma once

#include <atomic>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/agent/EditSource.h"
#include "plana/agent/UndoStack.h"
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
struct SceneLoadParams;
struct SceneSaveParams;
struct NavigationBakeParams;
struct SceneReloadParams;
struct SceneClearParams;
struct SimStepParams;
struct SimObserveParams;
struct SimSetPausedParams;
struct SimSetSpeedParams;
struct SimRewindParams;
struct SimStopParams;
struct WorldSendRequestParams;
struct WorldReadMessagesParams;
struct LogReadParams;
struct LogSetLevelParams;
struct DebugDrawParams;
struct EditUndoParams;
struct EditRedoParams;
struct EditHistoryParams;
struct EditRevertParams;
struct EngineQuitParams;
struct EngineRebuildRestartParams;
struct RenderCaptureParams;
struct CaptureReadParams;
struct CaptureRestoreParams;
struct PerformanceInspectParams;
struct MaterialInspectParams;
struct MaterialPatchParams;
struct MaterialResetParams;
struct MaterialSaveParams;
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
struct AssetImportParams;
struct ContentReloadParams;
struct TuningPatchParams;
struct TuningSaveParams;
struct PlaytestRunParams;

struct RebuildRestartOptions {
    bool Fresh = false;
};

// One agent session at a time may hold the engine: agent.auth with "claim": true, kept until that connection closes.
// Every agent server of the engine shares it (the Editor AI chat runs its own), so plana_mcp.py relays take a free
// engine or start their own and parallel agent sessions never drive one engine.
class AgentSessionClaim {
public:
    [[nodiscard]] u64 MakeConnectionId() noexcept {
        return NextConnectionId.fetch_add(1, std::memory_order_relaxed);
    }
    [[nodiscard]] bool TryTake(u64 ConnectionId) noexcept {
        u64 Free = 0;
        return Holder.compare_exchange_strong(Free, ConnectionId, std::memory_order_acq_rel);
    }
    void Release(u64 ConnectionId) noexcept {
        u64 Held = ConnectionId;
        (void)Holder.compare_exchange_strong(Held, 0, std::memory_order_acq_rel);
    }

private:
    std::atomic<u64> Holder{0};
    std::atomic<u64> NextConnectionId{1};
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

    // Every edit the commands made, newest last; edit_undo and edit_redo move along it.
    [[nodiscard]] UndoStack& GetUndoStack() noexcept {
        return Undo;
    }
    [[nodiscard]] const UndoStack& GetUndoStack() const noexcept {
        return Undo;
    }

    [[nodiscard]] AgentSessionClaim& GetAgentSessionClaim() noexcept {
        return SessionClaim;
    }

    // The Editor AI chat makes it available while it can carry the restart out.
    [[nodiscard]] RebuildRestartSwitch& GetRebuildRestartSwitch() noexcept {
        return RebuildRestart;
    }

private:
    [[nodiscard]] static std::vector<EditorCommand> BuildCommands(const world::World& SourceWorld);
    static void AddWorldQueryCommands(std::vector<EditorCommand>& Table);
    static void AddWorldEditCommands(std::vector<EditorCommand>& Table, const world::World& SourceWorld);
    static void AddSimulationCommands(std::vector<EditorCommand>& Table);
    static void AddCaptureAndLogCommands(std::vector<EditorCommand>& Table);
    static void AddSceneCommands(std::vector<EditorCommand>& Table);
    static void AddEngineAndMaterialCommands(std::vector<EditorCommand>& Table);
    static void AddReplayCommands(std::vector<EditorCommand>& Table);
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
    // The undo step of the running command's source; call it just before the edit it records.
    [[nodiscard]] UndoStep& RecordUndoStep() {
        return Undo.RecordStep(*RunningSource, TargetRuntime);
    }
    // Fails while someone else holds Entity (the person drags one of its fields in the Inspector).
    [[nodiscard]] core::Result<void> CheckNotHeld(world::EntityId Entity) const;
    // An agent takes back only its own edits; the person takes back anyone's.
    [[nodiscard]] core::Result<void> CheckMayTakeBack(const UndoStep* Next, std::string_view Action) const;

    [[nodiscard]] core::Result<core::Json> HandleEditUndo(const EditUndoParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEditRedo(const EditRedoParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEditHistory(const EditHistoryParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEditRevert(const EditRevertParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEngineQuit(const EngineQuitParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEngineRebuildRestart(const EngineRebuildRestartParams& Params);

    [[nodiscard]] core::Result<core::Json> HandleWorldQuery(const WorldQueryParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEngineState(const EngineStateParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityInspect(const EntityTargetParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityLocalToWorld(const EntityLocalToWorldParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntitySpawn(const EntitySpawnParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityDuplicate(const EntityTargetParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityDespawn(const EntityTargetParams& Params);
    [[nodiscard]] core::Result<core::Json> HandlePrefabSpawn(const PrefabSpawnParams& Params);
    [[nodiscard]] core::Result<core::Json> HandlePrefabCreate(const PrefabCreateParams& Params);
    [[nodiscard]] core::Result<core::Json> HandlePrefabThumbnail(const PrefabThumbnailParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleAssetImport(const AssetImportParams& Params);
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
    [[nodiscard]] core::Result<core::Json> HandleContentReload(const ContentReloadParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleTuningPatch(const TuningPatchParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleTuningSave(const TuningSaveParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleLogRead(const LogReadParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleWorldSendRequest(const WorldSendRequestParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleWorldReadMessages(const WorldReadMessagesParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleLogSetLevel(const LogSetLevelParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSimSetPaused(const SimSetPausedParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSimSetSpeed(const SimSetSpeedParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSimRewind(const SimRewindParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSimStop(const SimStopParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleDebugDraw(const DebugDrawParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleMaterialInspect(const MaterialInspectParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleMaterialPatch(const MaterialPatchParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleMaterialReset(const MaterialResetParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleMaterialSave(const MaterialSaveParams& Params);

    [[nodiscard]] core::Result<core::Json> HandleReplaySave(const ReplaySaveParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleReplayPlay(const ReplayPlayParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleReplayInspect(const ReplayInspectParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleReplayStop(const ReplayStopParams& Params);
    [[nodiscard]] core::Result<core::Json> HandlePlaytestRun(const PlaytestRunParams& Params);

    [[nodiscard]] core::Json BuildObservation(const SimObserveParams& Specification);

    runtime::Runtime& TargetRuntime;
    const EditSource* RunningSource = nullptr;  // who runs the current command; set while one runs
    UndoStack Undo;
    u64 CommandsRun = 0;
    u64 CommandsFailed = 0;
    bool QuitRequested = false;
    RebuildRestartSwitch RebuildRestart;
    AgentSessionClaim SessionClaim;
    std::vector<EditorCommand> CachedCommands;
    usize CachedComponentCount = 0;
};

}  // namespace plana::agent
