#pragma once

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/agent/EditSource.h"
#include "plana/agent/UndoStack.h"
#include "plana/agent/UnsavedEditsFile.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/ContentCheck.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::world {
class World;
}

namespace plana::agent {

class EditorCommandRegistry;
class SceneRecorder;
struct SceneRecording;
class WorldEditor;
struct SceneLoadParams;
struct SceneSaveParams;
struct SceneChangesParams;
struct SceneDiscardParams;
struct SceneRecoverParams;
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
struct CaptureCompareParams;
struct RenderTurnaroundParams;
struct RenderRecordParams;
struct CaptureReadParams;
struct CaptureRestoreParams;
struct PerformanceInspectParams;
struct MaterialInspectParams;
struct MaterialPatchParams;
struct MaterialResetParams;
struct MaterialSaveParams;
struct ParticleInspectParams;
struct ParticlePatchParams;
struct ParticleResetParams;
struct ParticleSaveParams;
struct ParticlePlayParams;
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
struct PrefabCreateVariantParams;
struct PrefabThumbnailParams;
struct AssetImportParams;
struct ContentCheckParams;
struct ContentReloadParams;
struct TuningPatchParams;
struct TuningSaveParams;
struct PlaytestRunParams;

struct RebuildRestartOptions {
    bool Fresh = false;
};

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
        Holder.compare_exchange_strong(Held, 0, std::memory_order_acq_rel);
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
    Query,
    Edit,
    Control,
};

[[nodiscard]] const char* EditorCommandKindToString(EditorCommandKind Kind) noexcept;

using EditorCommandHandler = core::Result<core::Json> (*)(EditorCommandRegistry& Commands, const core::Json& Params);

struct EditorCommand {
    EditorCommandKind Kind = EditorCommandKind::Control;
    std::string_view Name;
    EditorCommandHandler Run = nullptr;
    std::string Description;
    core::Json InputSchema;
};

class EditorCommandRegistry {
public:
    explicit EditorCommandRegistry(runtime::Runtime& InRuntime) noexcept;
    ~EditorCommandRegistry();

    EditorCommandRegistry(const EditorCommandRegistry&) = delete;
    EditorCommandRegistry& operator=(const EditorCommandRegistry&) = delete;

    [[nodiscard]] runtime::Runtime& GetRuntime() const noexcept {
        return TargetRuntime;
    }

    [[nodiscard]] const std::vector<EditorCommand>& ListCommands();
    [[nodiscard]] const EditorCommand* FindCommand(std::string_view Name);

    [[nodiscard]] core::Result<core::Json> Invoke(
        std::string_view Name,
        const core::Json& Params,
        const EditSource& Source
    );

    [[nodiscard]] core::Json Inspect() const;

    // The newest warnings and errors logged after AfterSequence, as log_read gives them.
    [[nodiscard]] core::Json ReadNewProblems(u64 AfterSequence);

    // Runtime::CheckContent and the .playtest.json files, whose steps name commands of this registry.
    [[nodiscard]] runtime::ContentCheck CheckContent();

    [[nodiscard]] bool IsQuitRequested() const noexcept {
        return QuitRequested;
    }

    [[nodiscard]] UndoStack& GetUndoStack() noexcept {
        return Undo;
    }
    [[nodiscard]] const UndoStack& GetUndoStack() const noexcept {
        return Undo;
    }

    [[nodiscard]] SceneRecorder& GetRecorder() noexcept {
        return *Recorder;
    }
    // Records over the running engine's next frames; GetRecorder tells when it ends. OutputPath as in render_record,
    // which starts here too and waits; the paths of Wanted are filled in.
    [[nodiscard]] core::Result<void> StartRecording(const std::string& OutputPath, SceneRecording Wanted);

    [[nodiscard]] AgentSessionClaim& GetAgentSessionClaim() noexcept {
        return SessionClaim;
    }

    [[nodiscard]] RebuildRestartSwitch& GetRebuildRestartSwitch() noexcept {
        return RebuildRestart;
    }

    [[nodiscard]] UnsavedEditsFile& GetUnsavedEditsFile() noexcept {
        return UnsavedEdits;
    }
    // Called every frame by the Editor.
    void KeepUnsavedEdits(UnsavedEditsFile::TimePoint Now) {
        UnsavedEdits.Update(TargetRuntime, Undo, CommandsRun, Now);
    }
    // The run ended without asking the person about their edits, so the next Editor offers them.
    void KeepUnsavedEditsForNextRun() {
        UnsavedEdits.LeaveForNextRun(TargetRuntime, Undo);
    }

private:
    [[nodiscard]] static std::vector<EditorCommand> BuildCommands(const world::World& SourceWorld);
    static void AddWorldQueryCommands(std::vector<EditorCommand>& Table);
    static void AddWorldEditCommands(std::vector<EditorCommand>& Table, const world::World& SourceWorld);
    static void AddSimulationCommands(std::vector<EditorCommand>& Table, const world::World& SourceWorld);
    static void AddCaptureAndLogCommands(std::vector<EditorCommand>& Table);
    static void AddSceneCommands(std::vector<EditorCommand>& Table);
    static void AddEngineAndMaterialCommands(std::vector<EditorCommand>& Table);
    static void AddParticleCommands(std::vector<EditorCommand>& Table);
    static void AddReplayCommands(std::vector<EditorCommand>& Table);
    template <typename ParamsType>
    using EditHandler = core::Result<core::Json> (*)(WorldEditor& Editor, const ParamsType& Params);
    template <typename ParamsType>
    using RuntimeHandler = core::Result<core::Json> (EditorCommandRegistry::*)(const ParamsType& Params);

    template <EditorCommandKind Kind, typename ParamsType, EditHandler<ParamsType> Handler>
    [[nodiscard]] static EditorCommand MakeCommand(
        std::string_view Name,
        std::string_view Description,
        const core::Json& InputSchema
    );
    // An Edit command takes a WorldEditor, which records what it changes; the runtime itself is not for it.
    template <EditorCommandKind Kind, typename ParamsType, RuntimeHandler<ParamsType> Handler>
        requires(Kind != EditorCommandKind::Edit)
    [[nodiscard]] static EditorCommand MakeCommand(
        std::string_view Name,
        std::string_view Description,
        const core::Json& InputSchema
    );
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
    [[nodiscard]] static core::Result<core::Json> HandleEntitySpawn(
        WorldEditor& Editor,
        const EntitySpawnParams& Params
    );
    [[nodiscard]] static core::Result<core::Json> HandleEntityDuplicate(
        WorldEditor& Editor,
        const EntityTargetParams& Params
    );
    [[nodiscard]] static core::Result<core::Json> HandleEntityDespawn(
        WorldEditor& Editor,
        const EntityTargetParams& Params
    );
    [[nodiscard]] static core::Result<core::Json> HandlePrefabSpawn(
        WorldEditor& Editor,
        const PrefabSpawnParams& Params
    );
    [[nodiscard]] static core::Result<core::Json> HandlePrefabCreate(
        WorldEditor& Editor,
        const PrefabCreateParams& Params
    );
    [[nodiscard]] static core::Result<core::Json> HandlePrefabCreateVariant(
        WorldEditor& Editor,
        const PrefabCreateVariantParams& Params
    );
    [[nodiscard]] core::Result<core::Json> HandlePrefabThumbnail(const PrefabThumbnailParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleAssetImport(const AssetImportParams& Params);
    [[nodiscard]] static core::Result<core::Json> HandleEntityPatch(
        WorldEditor& Editor,
        const EntityPatchParams& Params
    );
    [[nodiscard]] core::Result<core::Json> HandleSimStep(const SimStepParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleRenderCapture(const RenderCaptureParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleCaptureCompare(const CaptureCompareParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleRenderTurnaround(const RenderTurnaroundParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleRenderRecord(const RenderRecordParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleCaptureRead(const CaptureReadParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleCaptureRestore(const CaptureRestoreParams& Params);
    [[nodiscard]] core::Result<core::Json> ReadCaptureMetadata(
        const std::string& Path,
        std::optional<f64> AtSec = std::nullopt
    );
    [[nodiscard]] core::Result<core::Json> HandlePerformanceSnapshot(const PerformanceInspectParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneLoad(const SceneLoadParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneSave(const SceneSaveParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneChanges(const SceneChangesParams& Params);
    [[nodiscard]] static core::Result<core::Json> HandleSceneDiscard(
        WorldEditor& Editor,
        const SceneDiscardParams& Params
    );
    [[nodiscard]] core::Result<core::Json> HandleSceneRecover(const SceneRecoverParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleNavigationBake(const NavigationBakeParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneReload(const SceneReloadParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneClear(const SceneClearParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleContentCheck(const ContentCheckParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleContentReload(const ContentReloadParams& Params);
    [[nodiscard]] static core::Result<core::Json> HandleTuningPatch(
        WorldEditor& Editor,
        const TuningPatchParams& Params
    );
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
    [[nodiscard]] static core::Result<core::Json> HandleMaterialPatch(
        WorldEditor& Editor,
        const MaterialPatchParams& Params
    );
    [[nodiscard]] static core::Result<core::Json> HandleMaterialReset(
        WorldEditor& Editor,
        const MaterialResetParams& Params
    );
    [[nodiscard]] core::Result<core::Json> HandleMaterialSave(const MaterialSaveParams& Params);

    [[nodiscard]] core::Result<core::Json> HandleParticleInspect(const ParticleInspectParams& Params);
    [[nodiscard]] static core::Result<core::Json> HandleParticlePatch(
        WorldEditor& Editor,
        const ParticlePatchParams& Params
    );
    [[nodiscard]] static core::Result<core::Json> HandleParticleReset(
        WorldEditor& Editor,
        const ParticleResetParams& Params
    );
    [[nodiscard]] core::Result<core::Json> HandleParticleSave(const ParticleSaveParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleParticlePlay(const ParticlePlayParams& Params);

    [[nodiscard]] core::Result<core::Json> HandleReplaySave(const ReplaySaveParams& Params);
    // A .replay.json file, or the play inside a recording.
    [[nodiscard]] core::Result<core::Json> ReadReplay(const std::string& Path);
    [[nodiscard]] core::Result<core::Json> HandleReplayPlay(const ReplayPlayParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleReplayInspect(const ReplayInspectParams& Params);
    [[nodiscard]] core::Result<core::Json> HandleReplayStop(const ReplayStopParams& Params);
    [[nodiscard]] core::Result<core::Json> HandlePlaytestRun(const PlaytestRunParams& Params);

    [[nodiscard]] core::Json BuildObservation(const SimObserveParams& Specification);

    runtime::Runtime& TargetRuntime;
    const EditSource* RunningSource = nullptr;
    UndoStack Undo;
    UnsavedEditsFile UnsavedEdits;
    u64 CommandsRun = 0;
    u64 CommandsFailed = 0;
    bool QuitRequested = false;
    RebuildRestartSwitch RebuildRestart;
    AgentSessionClaim SessionClaim;
    std::unique_ptr<SceneRecorder> Recorder;
    std::vector<EditorCommand> CachedCommands;
    std::string CachedTypeNames;
};

}  // namespace plana::agent
