#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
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

// How the engine comes back after a rebuild and restart (engine_rebuild_restart's arguments).
struct RebuildRestartOptions {
    // Start the scene from its file instead of going on where the game was (a Fast Restart, Runtime::WriteFastRestart).
    bool Fresh = false;
};

// Rebuild and restart for the DevTools AI chat. The chat panel, a host that can rebuild and relaunch this process,
// owns one and marks it available; every agent connection of the process shares it
// (AgentDispatcher::SetRebuildRestartSwitch), so `engine_rebuild_restart` from the chat's AI or from an external client
// on --agent-port records a request the panel takes and carries out. Without a host the command fails, so headless and
// plain runs never quit by it.
class RebuildRestartSwitch {
public:
    // Unavailable drops a request not yet taken.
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
    // The request, once; taking it clears it.
    [[nodiscard]] std::optional<RebuildRestartOptions> TakeRequest() noexcept {
        return std::exchange(Requested, std::nullopt);
    }

private:
    bool Available = false;
    std::optional<RebuildRestartOptions> Requested;
};

// What a tool may change. The kind is appended to every tool description, so agents know whether
// scene_save will keep the result.
enum class AgentToolKind : u8 {
    Query,  // Reads only: never changes the world, the simulation, the scene file or any other file.
    Edit,  // Changes the world and is recorded for scene_save (entity_spawn, entity_patch).
    Control,  // Drives the running engine (stepping, timeline, tuning, debug draw, files, reload, quit); never saved
              // as a scene edit.
};

[[nodiscard]] const char* AgentToolKindToString(AgentToolKind Kind) noexcept;

// Runs one tool on a params object that passed the tool's InputSchema.
using AgentToolHandler = core::Result<core::Json> (*)(AgentDispatcher& Dispatcher, const core::Json& Params);

struct AgentToolSpecification {
    AgentToolKind Kind = AgentToolKind::Control;
    // The one tool name, snake_case: the MCP tool name and the JSON-RPC method.
    // Always a string literal, so a view.
    std::string_view Name;
    // Every tool carries its handler, so a listed tool always runs.
    AgentToolHandler Run = nullptr;
    std::string Description;
    core::Json InputSchema;
};

// Transport-agnostic JSON-RPC 2.0 command processor bound to a specific Runtime instance.
// Must be invoked on the Runtime owner thread (e.g. at frame boundaries or in headless serve mode).
class AgentDispatcher {
public:
    explicit AgentDispatcher(runtime::Runtime& InRuntime) noexcept;

    // True after engine_quit: the transport loops stop and the host exits.
    [[nodiscard]] bool IsQuitRequested() const noexcept {
        return QuitRequested;
    }

    // Executes a parsed JSON-RPC 2.0 request object. Returns an empty json (is_null()) for
    // JSON-RPC notifications that omit "id".
    [[nodiscard]] core::Json ExecuteRequest(const core::Json& Request);

    // Parses raw UTF-8 JSON text (single request or batch array) and returns serialized response.
    [[nodiscard]] std::string ExecuteRequestText(std::string_view RawJsonText);

    // Runs one tool on its params object. On failure OutRpcErrorCode (when given) receives the JSON-RPC code of the
    // error response: -32601 for an unknown tool, -32000 for a capture or restart failing while it runs, -32603 for an
    // engine error inside the tool (core::ErrorCode::Internal), -32602 else.
    [[nodiscard]] core::Result<core::Json> InvokeMethod(
        std::string_view Method,
        const core::Json& Params,
        i32* OutRpcErrorCode = nullptr
    );

    // Journal that records this dispatcher's world changes for undo (the DevTools AI chat's); null records nothing.
    // The journal must outlive the dispatcher or be detached first.
    void SetUndoJournal(AgentUndoJournal* Journal) noexcept {
        UndoJournal = Journal;
    }

    // The process's rebuild-restart switch (DevTools AI chat); null refuses engine_rebuild_restart.
    void SetRebuildRestartSwitch(std::shared_ptr<RebuildRestartSwitch> Switch) noexcept {
        RebuildRestart = std::move(Switch);
    }

    [[nodiscard]] std::vector<AgentToolSpecification> BuildToolCatalog() const;
    [[nodiscard]] static std::vector<AgentToolSpecification> BuildDefaultToolCatalog();

    [[nodiscard]] core::Json Inspect() const;

private:
    // The catalog entry for an RPC method (its InputSchema checks the params), or null for an unknown method.
    [[nodiscard]] const AgentToolSpecification* FindTool(std::string_view Name);
    // AgentToolCatalog.cpp: the tools, their schemas (component schemas from SourceWorld's registry) and handlers.
    [[nodiscard]] static std::vector<AgentToolSpecification> BuildToolCatalogForWorld(const world::World& SourceWorld);
    // The AgentToolHandler of a handler that only needs the params.
    template <core::Result<core::Json> (AgentDispatcher::*Handler)(const core::Json&)>
    [[nodiscard]] static core::Result<core::Json> CallHandler(AgentDispatcher& Dispatcher, const core::Json& Params) {
        return (Dispatcher.*Handler)(Params);
    }
    // Result, after telling the undo journal that a successful call replaced the scene.
    [[nodiscard]] core::Result<core::Json> NoteSceneReplacedOnSuccess(core::Result<core::Json> Result);
    [[nodiscard]] core::Result<core::Json> HandleEngineQuit(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleEngineRebuildRestart(const core::Json& Params);

    [[nodiscard]] core::Result<core::Json> HandleWorldQuery(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleEngineState(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityInspect(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityLocalToWorld(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntitySpawn(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityDespawn(const core::Json& Params);
    // AgentPrefabTools.cpp
    [[nodiscard]] core::Result<core::Json> HandlePrefabSpawn(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandlePrefabCreate(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandlePrefabThumbnail(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleEntityPatch(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleSimStep(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleRenderCapture(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleCaptureRead(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleCaptureRestore(const core::Json& Params);
    // Reads the capture metadata JSON of the PNG named by Params["path"] (logical VFS path).
    [[nodiscard]] core::Result<core::Json> ReadCaptureMetadataParam(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandlePerformanceSnapshot(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneLoad(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneSave(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneReload(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleSceneClear(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleTuningPatch(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleLogRead(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleWorldSendRequest(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleWorldReadMessages(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleLogSetLevel(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleSimSetSpeed(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleDebugDraw(const core::Json& Params);
    [[nodiscard]] core::Result<core::Json> HandleMaterial(std::string_view Action, const core::Json& Params);

    // replay_save / play / inspect / stop (AgentReplay.cpp); Action is the part after "replay_".
    [[nodiscard]] core::Result<core::Json> HandleReplay(std::string_view Action, const core::Json& Params);
    // playtest_run (AgentPlaytest.cpp): plays a .playtest.json scenario through this dispatcher's tools.
    [[nodiscard]] core::Result<core::Json> HandlePlaytestRun(const core::Json& Params);

    // sim_step "observe" (checked by the tool schema before stepping), built after the frames ran.
    [[nodiscard]] core::Json BuildObservation(const core::Json& Specification);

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
