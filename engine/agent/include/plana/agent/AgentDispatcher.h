#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

class AgentUndoJournal;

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
        Requested = Requested && Available;
    }
    [[nodiscard]] bool IsAvailable() const noexcept {
        return Available;
    }
    void Request() noexcept {
        Requested = Available;
    }
    // True once per request; clears it.
    [[nodiscard]] bool TakeRequest() noexcept {
        return std::exchange(Requested, false);
    }

private:
    bool Available = false;
    bool Requested = false;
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

struct AgentToolSpecification {
    AgentToolKind Kind = AgentToolKind::Control;
    // The one tool name, snake_case: the MCP tool name and the JSON-RPC method.
    // Always a string literal, so a view.
    std::string_view Name;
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

    // Dispatches a single method + params object directly, returning Ok/Result or ErrorMessage.
    [[nodiscard]] bool InvokeMethod(
        std::string_view Method,
        const core::Json& Params,
        core::Json& OutResult,
        i32& OutErrorCode,
        std::string& OutErrorMessage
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

    [[nodiscard]] bool HandleWorldQuery(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleSubsystemInspect(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleEntityInspect(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleEntitySpawn(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleEntityDespawn(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    // AgentPrefabTools.cpp
    [[nodiscard]] bool HandlePrefabSpawn(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandlePrefabCreate(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandlePrefabThumbnail(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleEntityPatch(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleSimStep(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleRenderCapture(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleCaptureRead(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleCaptureRestore(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    // Reads the capture metadata JSON of the PNG named by Params["path"] (logical VFS path).
    [[nodiscard]] bool ReadCaptureMetadataParam(
        const core::Json& Params,
        core::Json& OutMetadata,
        std::string& OutError
    );
    [[nodiscard]] bool HandlePerformanceSnapshot(
        const core::Json& Params,
        core::Json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleSceneLoad(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleSceneSave(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleSceneReload(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleSceneClear(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleTuningGet(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleTuningPatch(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleLogRead(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleWorldSendRequest(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleLogSetLevel(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleSimSetSpeed(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleDebugDraw(const core::Json& Params, core::Json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleMaterial(
        std::string_view Action,
        const core::Json& Params,
        core::Json& OutResult,
        std::string& OutError
    );
    // timeline_play / pause / seek / inspect; Action is the part after "timeline_".
    [[nodiscard]] bool HandleTimeline(
        std::string_view Action,
        const core::Json& Params,
        core::Json& OutResult,
        std::string& OutError
    );

    // replay_save / play / inspect / stop (AgentReplay.cpp); Action is the part after "replay_".
    [[nodiscard]] bool HandleReplay(
        std::string_view Action,
        const core::Json& Params,
        core::Json& OutResult,
        std::string& OutError
    );

    // sim_step "observe": validated before stepping, built after the frames ran.
    [[nodiscard]] static bool ValidateObserveSpecification(const core::Json& Specification, std::string& OutError);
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
