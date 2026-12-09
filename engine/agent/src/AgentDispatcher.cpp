#include "plana/agent/AgentDispatcher.h"

#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "JsonRpcErrorCodes.h"
#include "JsonSchemaCheck.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Log.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

namespace {

core::Json MakeErrorResponse(const core::Json& Id, i32 Code, std::string_view Message) {
    return core::Json{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"error",
         {
             {"code", Code},
             {"message", std::string(Message)},
         }},
    };
}

core::Json MakeSuccessResponse(const core::Json& Id, core::Json Result) {
    return core::Json{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"result", std::move(Result)},
    };
}

}  // namespace

AgentDispatcher::AgentDispatcher(runtime::Runtime& InRuntime) noexcept
    : TargetRuntime(InRuntime) {}

core::Json AgentDispatcher::ExecuteRequest(const core::Json& Request) {
    if (!Request.IsObject()) {
        ++ErrorsReturned;
        return MakeErrorResponse(nullptr, RpcInvalidRequest, "Request must be a JSON object");
    }

    const bool HasId = Request.Contains("id");
    const core::Json IdValue = HasId ? Request["id"] : core::Json(nullptr);

    if (!Request.Contains("method") || !Request["method"].IsString()) {
        ++ErrorsReturned;
        return MakeErrorResponse(IdValue, RpcInvalidRequest, "Missing or non-string 'method' field");
    }

    core::Json Params = core::Json::MakeObject();
    if (Request.Contains("params") && !Request["params"].IsNull()) {
        if (!Request["params"].IsObject()) {
            ++ErrorsReturned;
            return MakeErrorResponse(IdValue, RpcInvalidParams, "'params' must be a JSON object");
        }
        Params = Request["params"];
    }

    ++RequestsHandled;
    core::Json Result;
    i32 ErrorCode = 0;
    std::string ErrorMessage;
    bool Ok = false;
    try {
        Ok = InvokeMethod(*Request["method"].AsString(), Params, Result, ErrorCode, ErrorMessage);
    } catch (const nlohmann::json::exception& Ex) {
        Ok = false;
        ErrorCode = RpcInvalidParams;
        ErrorMessage = std::format("invalid JSON parameter type: {}", Ex.what());
    } catch (const std::exception& Ex) {
        Ok = false;
        ErrorCode = RpcExecutionError;
        ErrorMessage = std::format("internal dispatch exception: {}", Ex.what());
    }

    if (!HasId) {
        return core::Json{};
    }

    if (!Ok) {
        ++ErrorsReturned;
        return MakeErrorResponse(IdValue, ErrorCode, ErrorMessage);
    }
    return MakeSuccessResponse(IdValue, std::move(Result));
}

std::string AgentDispatcher::ExecuteRequestText(std::string_view RawJsonText) {
    std::optional<core::Json> ParsedText = core::Json::Parse(RawJsonText);
    if (!ParsedText.has_value()) {
        ++ErrorsReturned;
        return core::ToCompactJsonText(MakeErrorResponse(nullptr, RpcParseError, "Invalid JSON payload"));
    }
    const core::Json& Parsed = *ParsedText;

    if (Parsed.IsArray()) {
        if (Parsed.IsEmpty()) {
            ++ErrorsReturned;
            return core::ToCompactJsonText(MakeErrorResponse(nullptr, RpcInvalidRequest, "Empty JSON-RPC batch"));
        }
        core::Json BatchOut = core::Json::MakeArray();
        for (const core::Json& Item : Parsed.Elements()) {
            core::Json Response = ExecuteRequest(Item);
            if (!Response.IsNull()) {
                BatchOut.PushBack(std::move(Response));
            }
        }
        return BatchOut.IsEmpty() ? std::string{} : core::ToCompactJsonText(BatchOut);
    }

    const core::Json Response = ExecuteRequest(Parsed);
    return Response.IsNull() ? std::string{} : core::ToCompactJsonText(Response);
}

bool AgentDispatcher::InvokeMethod(
    std::string_view Method,
    const core::Json& Params,
    core::Json& OutResult,
    i32& OutErrorCode,
    std::string& OutErrorMessage
) {
    OutErrorCode = RpcInvalidParams;
    // Every handler reads Params as an object; ExecuteRequest and the MCP bridge pass {} when params are absent.
    if (!Params.IsObject()) {
        OutErrorMessage = std::format("{} params must be a JSON object", Method);
        return false;
    }
    const AgentToolSpecification* Tool = FindTool(Method);
    if (Tool == nullptr) {
        OutErrorCode = RpcMethodNotFound;
        OutErrorMessage = std::format("Unknown tool '{}'", Method);
        if (Method.find('.') != std::string_view::npos) {
            OutErrorMessage += "; tool names use '_', never '.' (tools/list has them all)";
        }
        return false;
    }
    if (!CheckJsonAgainstSchema(Params, Tool->InputSchema, "params", OutErrorMessage)) {
        OutErrorMessage = std::format("{}: {}", Method, OutErrorMessage);
        return false;
    }

    if (Method == "world_query") {
        return HandleWorldQuery(Params, OutResult, OutErrorMessage);
    }
    if (Method == "subsystem_inspect") {
        return HandleSubsystemInspect(Params, OutResult, OutErrorMessage);
    }
    if (Method == "entity_inspect") {
        return HandleEntityInspect(Params, OutResult, OutErrorMessage);
    }
    if (Method == "entity_spawn") {
        return HandleEntitySpawn(Params, OutResult, OutErrorMessage);
    }
    if (Method == "entity_despawn") {
        return HandleEntityDespawn(Params, OutResult, OutErrorMessage);
    }
    if (Method == "prefab_spawn") {
        return HandlePrefabSpawn(Params, OutResult, OutErrorMessage);
    }
    if (Method == "prefab_create") {
        return HandlePrefabCreate(Params, OutResult, OutErrorMessage);
    }
    if (Method == "prefab_thumbnail") {
        return HandlePrefabThumbnail(Params, OutResult, OutErrorMessage);
    }
    if (Method == "entity_patch") {
        return HandleEntityPatch(Params, OutResult, OutErrorMessage);
    }
    if (Method == "sim_step") {
        return HandleSimStep(Params, OutResult, OutErrorMessage);
    }
    if (Method == "world_send_request") {
        return HandleWorldSendRequest(Params, OutResult, OutErrorMessage);
    }
    if (Method == "sim_set_speed") {
        return HandleSimSetSpeed(Params, OutResult, OutErrorMessage);
    }
    if (Method == "log_read") {
        return HandleLogRead(Params, OutResult, OutErrorMessage);
    }
    if (Method == "log_set_level") {
        return HandleLogSetLevel(Params, OutResult, OutErrorMessage);
    }
    if (Method == "render_capture") {
        const bool Ok = HandleRenderCapture(Params, OutResult, OutErrorMessage);
        if (!Ok) {
            OutErrorCode = RpcExecutionError;
        }
        return Ok;
    }
    if (Method == "capture_read") {
        return HandleCaptureRead(Params, OutResult, OutErrorMessage);
    }
    if (Method == "capture_restore") {
        const bool Ok = HandleCaptureRestore(Params, OutResult, OutErrorMessage);
        if (Ok && UndoJournal != nullptr && OutResult["scene_loaded"].AsBool().value_or(false)) {
            UndoJournal->NoteSceneReplaced();
        }
        return Ok;
    }
    if (Method == "perf_inspect") {
        return HandlePerformanceSnapshot(Params, OutResult, OutErrorMessage);
    }
    if (Method == "scene_load" || Method == "scene_reload" || Method == "scene_clear") {
        const bool Ok = (Method == "scene_load") ? HandleSceneLoad(Params, OutResult, OutErrorMessage)
            : (Method == "scene_reload")         ? HandleSceneReload(Params, OutResult, OutErrorMessage)
                                                 : HandleSceneClear(Params, OutResult, OutErrorMessage);
        if (Ok && UndoJournal != nullptr) {
            UndoJournal->NoteSceneReplaced();
        }
        return Ok;
    }
    if (Method == "scene_save") {
        return HandleSceneSave(Params, OutResult, OutErrorMessage);
    }
    if (Method == "replay_save" || Method == "replay_play" || Method == "replay_inspect" || Method == "replay_stop") {
        const bool Ok = HandleReplay(Method.substr(7), Params, OutResult, OutErrorMessage);
        if (Ok && Method == "replay_play" && UndoJournal != nullptr) {
            UndoJournal->NoteSceneReplaced();
        }
        return Ok;
    }
    if (Method == "tuning_inspect") {
        return HandleTuningGet(Params, OutResult, OutErrorMessage);
    }
    if (Method == "tuning_patch") {
        return HandleTuningPatch(Params, OutResult, OutErrorMessage);
    }
    if (Method == "debug_draw") {
        return HandleDebugDraw(Params, OutResult, OutErrorMessage);
    }
    if (Method == "material_inspect" || Method == "material_patch" || Method == "material_reset") {
        return HandleMaterial(Method.substr(9), Params, OutResult, OutErrorMessage);
    }
    if (Method == "timeline_play" || Method == "timeline_pause" || Method == "timeline_seek" ||
        Method == "timeline_inspect") {
        return HandleTimeline(Method.substr(9), Params, OutResult, OutErrorMessage);
    }
    if (Method == "engine_quit") {
        QuitRequested = true;
        TargetRuntime.GetPlatform().RequestQuit();
        PLANA_LOG_INFO(Agent, "Received engine_quit request");
        OutResult = core::Json{{"quitting", true}};
        return true;
    }

    if (Method == "engine_rebuild_restart") {
        if (!TargetRuntime.IsRebuildRestartAvailable()) {
            OutErrorCode = RpcExecutionError;
            OutErrorMessage =
                "engine_rebuild_restart works only from the DevTools AI chat; ask the user to rebuild "
                "and restart the engine";
            return false;
        }
        TargetRuntime.RequestRebuildRestart();
        PLANA_LOG_INFO(Agent, "Received engine_rebuild_restart request");
        OutResult = core::Json{
            {"restart_scheduled", true},
            {"next",
             "End your reply now. When it ends the engine quits, rebuilds, starts again in the same scene and "
             "sends you a message with the build result."},
        };
        return true;
    }

    OutErrorCode = RpcMethodNotFound;
    OutErrorMessage = std::format("Unknown tool '{}'", Method);
    return false;
}

core::Json AgentDispatcher::Inspect() const {
    return core::Json{
        {"subsystem", "plana::agent::AgentDispatcher"},
        {"requests_handled", RequestsHandled},
        {"errors_returned", ErrorsReturned},
        {"quit_requested", QuitRequested},
    };
}

}  // namespace plana::agent
