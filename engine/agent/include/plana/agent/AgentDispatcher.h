#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

class AgentDispatcher;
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

enum class AgentToolKind : u8 {
    Query,  // Reads only: never changes the world, the simulation, the scene file or any other file.
    Edit,  // Changes the world and is recorded for scene_save (entity_spawn, entity_patch).
    Control,  // Drives the running engine (stepping, timeline, tuning, debug draw, files, reload, quit); never saved
};

[[nodiscard]] const char* AgentToolKindToString(AgentToolKind Kind) noexcept;

using AgentToolHandler = core::Result<core::Json> (*)(AgentDispatcher& Dispatcher, const core::Json& Params);

struct AgentToolSpecification {
    AgentToolKind Kind = AgentToolKind::Control;
    std::string_view Name;
    AgentToolHandler Run = nullptr;
    std::string Description;
    core::Json InputSchema;
};

// Transport-agnostic JSON-RPC 2.0 command processor bound to a specific Runtime instance.
// Must be invoked on the Runtime owner thread (e.g. at frame boundaries or in headless serve mode).
class AgentDispatcher {
public:
    explicit AgentDispatcher(runtime::Runtime& InRuntime) noexcept;

    [[nodiscard]] bool IsQuitRequested() const noexcept {
        return QuitRequested;
    }

    [[nodiscard]] core::Json ExecuteRequest(const core::Json& Request);

    [[nodiscard]] std::string ExecuteRequestText(std::string_view RawJsonText);

    [[nodiscard]] core::Result<core::Json> InvokeMethod(
        std::string_view Method,
        const core::Json& Params,
        i32* OutRpcErrorCode = nullptr
    );

    void SetUndoJournal(AgentUndoJournal* Journal) noexcept {
        UndoJournal = Journal;
    }

    void SetRebuildRestartSwitch(std::shared_ptr<RebuildRestartSwitch> Switch) noexcept {
        RebuildRestart = std::move(Switch);
    }

    [[nodiscard]] std::vector<AgentToolSpecification> BuildToolCatalog() const;
    [[nodiscard]] static std::vector<AgentToolSpecification> BuildDefaultToolCatalog();

    [[nodiscard]] core::Json Inspect() const;

private:
    [[nodiscard]] const AgentToolSpecification* FindTool(std::string_view Name);
    [[nodiscard]] static std::vector<AgentToolSpecification> BuildToolCatalogForWorld(const world::World& SourceWorld);
    // A tool whose params are a reflected struct: the struct's schema is the tool's InputSchema, and its reflection
    // reads the params (an unknown key or a value out of range is an error).
    template <typename ParamsType, core::Result<core::Json> (AgentDispatcher::*Handler)(const ParamsType&)>
    [[nodiscard]] static core::Result<core::Json> CallTyped(AgentDispatcher& Dispatcher, const core::Json& Params) {
        core::Result<ParamsType> Typed = core::FieldCodec<ParamsType>::FromJson(Params);
        if (!Typed) {
            return core::Fail(std::move(Typed).error());
        }
        return (Dispatcher.*Handler)(*Typed);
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
    AgentUndoJournal* UndoJournal = nullptr;
    u64 RequestsHandled = 0;
    u64 ErrorsReturned = 0;
    bool QuitRequested = false;
    std::shared_ptr<RebuildRestartSwitch> RebuildRestart;
    std::vector<AgentToolSpecification> CachedToolCatalog;
    usize CachedToolCatalogComponentCount = 0;
};

}  // namespace plana::agent
