#include "plana/agent/AgentDispatcher.h"

#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "AgentToolParams.h"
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
    core::Result<core::Json> Result = InvokeMethod(*Request["method"].AsString(), Params, &ErrorCode);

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
        } else if (Method == "subsystem_inspect") {
            Message +=
                "; World values (entities, components, tunings, game resources) are world_query, engine "
                "internals engine_state";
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

    core::Result<core::Json> Result = Tool->Run(*this, Params);
    if (!Result) {
        const core::ErrorCode Code = Result.error().Code;
        return Refuse(RpcCodeForToolFailure(Method, Code), Code, std::move(Result).error().Message);
    }
    return Result;
}

core::Result<core::Json> AgentDispatcher::NoteSceneReplacedOnSuccess(core::Result<core::Json> Result) {
    if (Result && UndoJournal != nullptr) {
        UndoJournal->NoteSceneReplaced();
    }
    return Result;
}

const core::TypeDescriptor& EngineQuitParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<EngineQuitParams>("EngineQuitParams").Build();
    return Descriptor;
}

const core::TypeDescriptor& EngineRebuildRestartParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EngineRebuildRestartParams>("EngineRebuildRestartParams")
            .Field("Fresh", &EngineRebuildRestartParams::Fresh)
            .Describe("Start the scene from its file instead of where the game was")
            .Build();
    return Descriptor;
}

core::Result<core::Json> AgentDispatcher::HandleEngineQuit(const EngineQuitParams& /*Params*/) {
    QuitRequested = true;
    TargetRuntime.GetPlatform().RequestQuit();
    PLANA_LOG_INFO(Agent, "Received engine_quit request");
    return core::Json{{"quitting", true}};
}

core::Result<core::Json> AgentDispatcher::HandleEngineRebuildRestart(const EngineRebuildRestartParams& Params) {
    const RebuildRestartOptions Options{.Fresh = Params.Fresh};
    if (RebuildRestart == nullptr || !RebuildRestart->IsAvailable()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "engine_rebuild_restart works only from the DevTools AI chat; ask the user to rebuild "
            "and restart the engine"
        );
    }
    RebuildRestart->Request(Options);
    PLANA_LOG_INFO(Agent, "Received engine_rebuild_restart request (fresh: {})", Options.Fresh);
    return core::Json{
        {"restart_scheduled", true},
        {"next",
         Options.Fresh ? "End your reply now. When it ends the engine quits, rebuilds, starts the scene again from its "
                         "file and sends you a message with the build result."
                       : "End your reply now. When it ends the engine quits, rebuilds, starts again where the game was "
                         "and sends you a message with the build result and what did not carry over."},
    };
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
