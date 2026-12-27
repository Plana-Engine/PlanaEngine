#pragma once

#include <string>
#include <string_view>
#include <utility>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::agent {

inline constexpr i32 RpcParseError = -32700;
inline constexpr i32 RpcInvalidRequest = -32600;
inline constexpr i32 RpcMethodNotFound = -32601;
inline constexpr i32 RpcInvalidParams = -32602;
inline constexpr i32 RpcInternalError = -32603;
inline constexpr i32 RpcExecutionError = -32000;

[[nodiscard]] constexpr i32 RpcCodeForToolFailure(std::string_view Method, core::ErrorCode Code) noexcept {
    if (Method == "render_capture" || Method == "engine_rebuild_restart") {
        return RpcExecutionError;
    }
    return (Code == core::ErrorCode::Internal) ? RpcInternalError : RpcInvalidParams;
}

[[nodiscard]] inline core::Json MakeSuccessResponse(const core::Json& Id, core::Json Result) {
    return core::Json{
        {"jsonrpc", "2.0"},
        {"id", Id},
        {"result", std::move(Result)},
    };
}

[[nodiscard]] inline core::Json MakeErrorResponse(const core::Json& Id, i32 Code, std::string_view Message) {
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

}  // namespace plana::agent
