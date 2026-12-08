#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

class AgentUndoJournal;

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
    nlohmann::json InputSchema;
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
    [[nodiscard]] nlohmann::json ExecuteRequest(const nlohmann::json& Request);

    // Parses raw UTF-8 JSON text (single request or batch array) and returns serialized response.
    [[nodiscard]] std::string ExecuteRequestText(std::string_view RawJsonText);

    // Dispatches a single method + params object directly, returning Ok/Result or ErrorMessage.
    [[nodiscard]] bool InvokeMethod(
        std::string_view Method,
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        i32& OutErrorCode,
        std::string& OutErrorMessage
    );

    // Journal that records this dispatcher's world changes for undo (the DevTools AI chat's); null records nothing.
    // The journal must outlive the dispatcher or be detached first.
    void SetUndoJournal(AgentUndoJournal* Journal) noexcept {
        UndoJournal = Journal;
    }

    [[nodiscard]] std::vector<AgentToolSpecification> BuildToolCatalog() const;
    [[nodiscard]] static std::vector<AgentToolSpecification> BuildDefaultToolCatalog();

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    // The catalog entry for an RPC method (its InputSchema checks the params), or null for an unknown method.
    [[nodiscard]] const AgentToolSpecification* FindTool(std::string_view Name);

    [[nodiscard]] bool HandleWorldQuery(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleSubsystemInspect(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleEntityInspect(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleEntitySpawn(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleEntityDespawn(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    // AgentPrefabTools.cpp
    [[nodiscard]] bool HandlePrefabSpawn(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandlePrefabCreate(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandlePrefabThumbnail(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleEntityPatch(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleSimStep(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleRenderCapture(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleCaptureRead(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleCaptureRestore(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    // Reads the capture metadata JSON of the PNG named by Params["path"] (logical VFS path).
    [[nodiscard]] bool ReadCaptureMetadataParam(
        const nlohmann::json& Params,
        nlohmann::json& OutMetadata,
        std::string& OutError
    );
    [[nodiscard]] bool HandlePerformanceSnapshot(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleSceneLoad(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleSceneSave(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleSceneReload(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleSceneClear(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleTuningGet(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleTuningPatch(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleLogRead(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleWorldSendRequest(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleLogSetLevel(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleSimSetSpeed(
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    [[nodiscard]] bool HandleDebugDraw(const nlohmann::json& Params, nlohmann::json& OutResult, std::string& OutError);
    [[nodiscard]] bool HandleMaterial(
        std::string_view Action,
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );
    // timeline_play / pause / seek / inspect; Action is the part after "timeline_".
    [[nodiscard]] bool HandleTimeline(
        std::string_view Action,
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );

    // replay_save / play / inspect / stop (AgentReplay.cpp); Action is the part after "replay_".
    [[nodiscard]] bool HandleReplay(
        std::string_view Action,
        const nlohmann::json& Params,
        nlohmann::json& OutResult,
        std::string& OutError
    );

    // sim_step "observe": validated before stepping, built after the frames ran.
    [[nodiscard]] static bool ValidateObserveSpecification(const nlohmann::json& Specification, std::string& OutError);
    [[nodiscard]] nlohmann::json BuildObservation(const nlohmann::json& Specification);

    runtime::Runtime& TargetRuntime;
    AgentUndoJournal* UndoJournal = nullptr;
    u64 RequestsHandled = 0;
    u64 ErrorsReturned = 0;
    bool QuitRequested = false;
    std::vector<AgentToolSpecification> CachedToolCatalog;
    usize CachedToolCatalogComponentCount = 0;
};

}  // namespace plana::agent
