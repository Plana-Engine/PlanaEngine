#pragma once

namespace plana::agent {

// JSON-RPC 2.0 error codes used by the agent server and the MCP bridge.
inline constexpr int RpcParseError = -32700;
inline constexpr int RpcInvalidRequest = -32600;
inline constexpr int RpcMethodNotFound = -32601;
inline constexpr int RpcInvalidParams = -32602;
inline constexpr int RpcInternalError = -32603;
// Server-defined: the request was valid but the engine could not carry it out.
inline constexpr int RpcExecutionError = -32000;

}  // namespace plana::agent
