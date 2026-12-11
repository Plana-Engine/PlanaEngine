#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"

namespace plana::agent {

// Agent IPC connection authentication.
//
// Every AgentIpcServer start generates a random token. A client must send `agent.auth` with that token as the
// first message on a connection; anything else (including an HTTP request a web page sends to 127.0.0.1) closes
// the connection before any RPC runs. Threat model: web pages and other OS user accounts. A process running as
// the same user can read the token file and is out of scope.
//
// Token discovery for AgentIpcClient, in order: an explicit token (`AgentIpcClient::SetAuthToken`), the
// `PLANA_AGENT_TOKEN` environment variable, then the server's per-port token file in the agent token directory.
// scripts/plana_mcp.py reads the same token files (and finds the newest running engine by them), so its rules for the
// directory below must stay the same as GetDefaultAgentTokenDirectory.

inline constexpr std::string_view AgentAuthMethod = "agent.auth";
inline constexpr std::string_view AgentTokenEnvironmentVar = "PLANA_AGENT_TOKEN";
inline constexpr std::string_view AgentTokenDirectoryEnvironmentVar = "PLANA_AGENT_TOKEN_DIR";

// Per-user directory holding `<port>.token` files: `PLANA_AGENT_TOKEN_DIR` if set, else
// `%LOCALAPPDATA%\PlanaEngine\agent` (Windows), `$XDG_RUNTIME_DIR/plana/agent`, or `~/.local/state/plana/agent`.
[[nodiscard]] std::filesystem::path GetDefaultAgentTokenDirectory();
[[nodiscard]] std::filesystem::path GetAgentTokenFilePath(const std::filesystem::path& Directory, u16 Port);
// The newest started engine's MCP description (McpServerBridge::DescribeServer), which scripts/plana_mcp.py answers
// initialize and tools/list with while no engine runs.
[[nodiscard]] std::filesystem::path GetAgentToolCatalogFilePath(const std::filesystem::path& Directory);

// 64 lowercase hex characters (256 bits) from std::random_device.
[[nodiscard]] std::string GenerateAgentAuthToken();

// Compares without an early exit on the first differing byte.
[[nodiscard]] bool AgentTokensEqual(std::string_view Expected, std::string_view Provided) noexcept;

// Writes the token file (owner read/write only on POSIX), replacing a stale one for the same port.
[[nodiscard]] bool WriteAgentTokenFile(const std::filesystem::path& FilePath, std::string_view Token);
// Empty string when the file is missing or unreadable.
[[nodiscard]] std::string ReadAgentTokenFile(const std::filesystem::path& FilePath);

// Resolves the token a client presents for Port (see the discovery order above). Empty when none is found.
[[nodiscard]] std::string ResolveClientAgentToken(
    std::string_view ExplicitToken,
    const std::filesystem::path& TokenDirectory,
    u16 Port
);

// True when Buffer (after leading CR/LF) starts with an HTTP request line (`GET `, `POST `, `OPTIONS `, ...).
[[nodiscard]] bool LooksLikeHttpRequest(std::string_view Buffer) noexcept;

}  // namespace plana::agent
