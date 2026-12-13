#pragma once

#include <string_view>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::agent {

// JSON-RPC 2.0 error codes used by the agent server and the MCP bridge.
inline constexpr i32 RpcParseError = -32700;
inline constexpr i32 RpcInvalidRequest = -32600;
inline constexpr i32 RpcMethodNotFound = -32601;
inline constexpr i32 RpcInvalidParams = -32602;
inline constexpr i32 RpcInternalError = -32603;
// Server-defined: the request was valid but the engine could not carry it out.
inline constexpr i32 RpcExecutionError = -32000;

// The JSON-RPC code of a tool call that ran and failed with Code: render_capture and engine_rebuild_restart fail
// while running, the other tools on what their params ask, unless the engine itself failed inside the tool.
[[nodiscard]] constexpr i32 RpcCodeForToolFailure(std::string_view Method, core::ErrorCode Code) noexcept {
    if (Method == "render_capture" || Method == "engine_rebuild_restart") {
        return RpcExecutionError;
    }
    return (Code == core::ErrorCode::Internal) ? RpcInternalError : RpcInvalidParams;
}

}  // namespace plana::agent
