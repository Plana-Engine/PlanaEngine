#include "plana/agent/AgentDispatcher.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "JsonRpcErrorCodes.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Types.h"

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

AgentDispatcher::AgentDispatcher(EditorCommandRegistry& InCommands, std::string InSessionId)
    : Commands(InCommands)
    , Source(EditSource::Agent(std::move(InSessionId))) {}

core::Json AgentDispatcher::ExecuteRequest(const core::Json& Request) {
    if (!Request.IsObject()) {
        return MakeErrorResponse(nullptr, RpcInvalidRequest, "Request must be a JSON object");
    }

    const bool HasId = Request.Contains("id");
    const core::Json IdValue = HasId ? Request["id"] : core::Json(nullptr);

    if (!Request.Contains("method") || !Request["method"].IsString()) {
        return MakeErrorResponse(IdValue, RpcInvalidRequest, "Missing or non-string 'method' field");
    }

    core::Json Params = core::Json::MakeObject();
    if (Request.Contains("params") && !Request["params"].IsNull()) {
        if (!Request["params"].IsObject()) {
            return MakeErrorResponse(IdValue, RpcInvalidParams, "'params' must be a JSON object");
        }
        Params = Request["params"];
    }

    i32 ErrorCode = 0;
    core::Result<core::Json> Result = InvokeMethod(*Request["method"].AsString(), Params, &ErrorCode);

    if (!HasId) {
        return core::Json{};
    }

    if (!Result) {
        return MakeErrorResponse(IdValue, ErrorCode, Result.error().Message);
    }
    return MakeSuccessResponse(IdValue, *std::move(Result));
}

std::string AgentDispatcher::ExecuteRequestText(std::string_view RawJsonText) {
    const core::Result<core::Json> ParsedText = core::Json::Parse(RawJsonText);
    if (!ParsedText) {
        return core::ToCompactJsonText(
            MakeErrorResponse(nullptr, RpcParseError, "Invalid JSON payload: " + ParsedText.error().Message)
        );
    }
    const core::Json& Parsed = *ParsedText;

    if (Parsed.IsArray()) {
        if (Parsed.IsEmpty()) {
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
    core::Result<core::Json> Result = Commands.Invoke(Method, Params, Source);
    if (!Result && OutRpcErrorCode != nullptr) {
        const bool IsKnown = !Params.IsObject() || Commands.FindCommand(Method) != nullptr;
        *OutRpcErrorCode = IsKnown ? RpcCodeForToolFailure(Method, Result.error().Code) : RpcMethodNotFound;
    }
    return Result;
}

}  // namespace plana::agent
