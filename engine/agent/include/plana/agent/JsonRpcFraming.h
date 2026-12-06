#pragma once

#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::agent {

// Header lines of Content-Length framed JSON-RPC (LSP / MCP style), shared by the agent IPC server and the MCP stdio
// bridge. Header names match case-insensitively, as in HTTP.

inline constexpr usize MaxJsonRpcFrameBytes = 64ULL * 1024ULL * 1024ULL;

// True when Line starts with a `Content-Length:` or `Content-Type:` header name, in any letter case.
[[nodiscard]] bool IsJsonRpcFramingHeader(std::string_view Line) noexcept;

enum class ContentLengthHeader : u8 {
    NotContentLength,  // Line is some other header.
    Valid,  // OutLength holds the body size.
    Invalid,  // Not a plain decimal number (e.g. "10abc", "-1", empty) or larger than MaxJsonRpcFrameBytes.
};

// Reads one header line (without its line ending). Spaces and tabs around the number are allowed.
[[nodiscard]] ContentLengthHeader ParseContentLengthHeader(std::string_view Line, usize& OutLength) noexcept;

// Takes the next message off the front of Buffer: a Content-Length framed one (OutUsedHeaders = true) or one
// newline-terminated JSON line. Returns false while the message is incomplete. A header block without exactly one
// valid Content-Length is dropped from Buffer and also returns false.
[[nodiscard]] bool ExtractJsonRpcMessage(std::string& Buffer, std::string& OutPayload, bool& OutUsedHeaders);

}  // namespace plana::agent
