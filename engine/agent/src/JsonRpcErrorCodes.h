#pragma once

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

}  // namespace plana::agent
