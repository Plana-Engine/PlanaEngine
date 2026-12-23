#pragma once

#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::agent {

inline constexpr std::string_view McpHttpPath = "/mcp";

// MCP over HTTP ("Streamable HTTP"), as far as a server needs it that answers every request at once and never speaks
// first: one POST, one JSON answer. This is what stands before a request's body.
struct McpHttpHead {
    std::string Method;
    std::string Path;
    // Of "Authorization: Bearer <token>".
    std::string BearerToken;
    // Only a web page sends one.
    bool HasOrigin = false;
    usize BodyBytes = 0;
};

enum class McpHttpRead : u8 {
    Incomplete,
    Complete,
    Malformed,
};

// Takes one head out of Buffer, leaving its body. Only bodies with a Content-Length are understood.
[[nodiscard]] McpHttpRead ExtractMcpHttpHead(std::string& Buffer, McpHttpHead& OutHead);

enum class McpHttpStatus : u16 {
    Ok = 200,
    Accepted = 202,
    NotFound = 404,
    MethodNotAllowed = 405,
};

[[nodiscard]] std::string MakeMcpHttpResponse(McpHttpStatus Status, std::string_view JsonBody = {});

}  // namespace plana::agent
