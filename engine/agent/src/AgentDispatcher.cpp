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
    i32 ErrorCode = 0;
    core::Result<core::Json> Result = core::Fail(core::ErrorCode::Internal, "tool call did not run");
    try {
        Result = InvokeMethod(*Request["method"].AsString(), Params, &ErrorCode);
    } catch (const std::exception& Ex) {
        ErrorCode = RpcExecutionError;
        Result = core::Fail(core::ErrorCode::Internal, std::format("internal dispatch exception: {}", Ex.what()));
    }

    if (!HasId) {
        return core::Json{};
    }

    if (!Result) {
        ++ErrorsReturned;
        return MakeErrorResponse(IdValue, ErrorCode, Result.error().Message);
    }
    return MakeSuccessResponse(IdValue, *std::move(Result));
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

core::Result<core::Json> AgentDispatcher::InvokeMethod(
    std::string_view Method,
    const core::Json& Params,
    i32* OutRpcErrorCode
) {
    const auto Refuse = [OutRpcErrorCode](i32 RpcCode, core::ErrorCode Code, std::string Message) {
        if (OutRpcErrorCode != nullptr) {
            *OutRpcErrorCode = RpcCode;
        }
        return core::Fail(Code, std::move(Message));
    };
    // Every handler reads Params as an object; ExecuteRequest and the MCP bridge pass {} when params are absent.
    if (!Params.IsObject()) {
        return Refuse(
            RpcInvalidParams,
            core::ErrorCode::InvalidData,
            std::format("{} params must be a JSON object", Method)
        );
    }
    const AgentToolSpecification* Tool = FindTool(Method);
    if (Tool == nullptr) {
        std::string Message = std::format("Unknown tool '{}'", Method);
        if (Method.find('.') != std::string_view::npos) {
            Message += "; tool names use '_', never '.' (tools/list has them all)";
        }
        return Refuse(RpcMethodNotFound, core::ErrorCode::NotFound, std::move(Message));
    }
    if (core::Result<void> Checked = CheckJsonAgainstSchema(Params, Tool->InputSchema, "params"); !Checked) {
        return Refuse(
            RpcInvalidParams,
            core::ErrorCode::InvalidData,
            std::format("{}: {}", Method, Checked.error().Message)
        );
    }

    core::Result<core::Json> Result = RunTool(Method, Params);
    if (!Result) {
        // render_capture and engine_rebuild_restart fail while running, the other tools on what their params ask.
        const i32 RpcCode = (Method == "render_capture" || Method == "engine_rebuild_restart") ? RpcExecutionError
            : (Result.error().Code == core::ErrorCode::Internal)                               ? RpcMethodNotFound
                                                                                               : RpcInvalidParams;
        const core::ErrorCode Code = Result.error().Code;
        return Refuse(RpcCode, Code, std::move(Result).error().Message);
    }
    return Result;
}

core::Result<core::Json> AgentDispatcher::RunTool(std::string_view Method, const core::Json& Params) {
    if (Method == "world_query") {
        return HandleWorldQuery(Params);
    }
    if (Method == "subsystem_inspect") {
        return HandleSubsystemInspect(Params);
    }
    if (Method == "entity_inspect") {
        return HandleEntityInspect(Params);
    }
    if (Method == "entity_spawn") {
        return HandleEntitySpawn(Params);
    }
    if (Method == "entity_despawn") {
        return HandleEntityDespawn(Params);
    }
    if (Method == "prefab_spawn") {
        return HandlePrefabSpawn(Params);
    }
    if (Method == "prefab_create") {
        return HandlePrefabCreate(Params);
    }
    if (Method == "prefab_thumbnail") {
        return HandlePrefabThumbnail(Params);
    }
    if (Method == "entity_patch") {
        return HandleEntityPatch(Params);
    }
    if (Method == "sim_step") {
        return HandleSimStep(Params);
    }
    if (Method == "world_send_request") {
        return HandleWorldSendRequest(Params);
    }
    if (Method == "world_read_messages") {
        return HandleWorldReadMessages(Params);
    }
    if (Method == "world_write_message") {
        return HandleWorldWriteMessage(Params);
    }
    if (Method == "sim_set_speed") {
        return HandleSimSetSpeed(Params);
    }
    if (Method == "log_read") {
        return HandleLogRead(Params);
    }
    if (Method == "log_set_level") {
        return HandleLogSetLevel(Params);
    }
    if (Method == "render_capture") {
        return HandleRenderCapture(Params);
    }
    if (Method == "capture_read") {
        return HandleCaptureRead(Params);
    }
    if (Method == "capture_restore") {
        core::Result<core::Json> Restored = HandleCaptureRestore(Params);
        if (Restored && UndoJournal != nullptr && (*Restored)["scene_loaded"].AsBool().value_or(false)) {
            UndoJournal->NoteSceneReplaced();
        }
        return Restored;
    }
    if (Method == "perf_inspect") {
        return HandlePerformanceSnapshot(Params);
    }
    if (Method == "scene_load" || Method == "scene_reload" || Method == "scene_clear") {
        core::Result<core::Json> Replaced = (Method == "scene_load") ? HandleSceneLoad(Params)
            : (Method == "scene_reload")                             ? HandleSceneReload(Params)
                                                                     : HandleSceneClear(Params);
        if (Replaced && UndoJournal != nullptr) {
            UndoJournal->NoteSceneReplaced();
        }
        return Replaced;
    }
    if (Method == "scene_save") {
        return HandleSceneSave(Params);
    }
    if (Method == "replay_save" || Method == "replay_play" || Method == "replay_inspect" || Method == "replay_stop") {
        core::Result<core::Json> Replayed = HandleReplay(Method.substr(7), Params);
        if (Replayed && Method == "replay_play" && UndoJournal != nullptr) {
            UndoJournal->NoteSceneReplaced();
        }
        return Replayed;
    }
    if (Method == "tuning_inspect") {
        return HandleTuningGet(Params);
    }
    if (Method == "tuning_patch") {
        return HandleTuningPatch(Params);
    }
    if (Method == "debug_draw") {
        return HandleDebugDraw(Params);
    }
    if (Method == "material_inspect" || Method == "material_patch" || Method == "material_reset") {
        return HandleMaterial(Method.substr(9), Params);
    }
    if (Method == "timeline_inspect") {
        return HandleTimelineInspect(Params);
    }
    if (Method == "engine_quit") {
        QuitRequested = true;
        TargetRuntime.GetPlatform().RequestQuit();
        PLANA_LOG_INFO(Agent, "Received engine_quit request");
        return core::Json{{"quitting", true}};
    }

    if (Method == "engine_rebuild_restart") {
        if (RebuildRestart == nullptr || !RebuildRestart->IsAvailable()) {
            return core::Fail(
                core::ErrorCode::Refused,
                "engine_rebuild_restart works only from the DevTools AI chat; ask the user to rebuild "
                "and restart the engine"
            );
        }
        RebuildRestart->Request();
        PLANA_LOG_INFO(Agent, "Received engine_rebuild_restart request");
        return core::Json{
            {"restart_scheduled", true},
            {"next",
             "End your reply now. When it ends the engine quits, rebuilds, starts again in the same scene and "
             "sends you a message with the build result."},
        };
    }

    // A catalog tool without a handler here is an engine bug; the client hears of it as an unknown method.
    return core::Fail(core::ErrorCode::Internal, std::format("Unknown tool '{}'", Method));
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
