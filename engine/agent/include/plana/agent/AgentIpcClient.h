#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::agent {

// Loopback TCP JSON-RPC 2.0 client for CLI attach, MCP remote bridging, and multi-instance tests.
// Connect authenticates with the server's token (discovery order in AgentAuth.h).
class AgentIpcClient {
public:
    AgentIpcClient();
    ~AgentIpcClient();

    AgentIpcClient(const AgentIpcClient&) = delete;
    AgentIpcClient& operator=(const AgentIpcClient&) = delete;

    // Token sent by Connect instead of PLANA_AGENT_TOKEN / the token file (CLI `--agent-token`).
    void SetAuthToken(std::string Token);
    // Directory searched for `<port>.token`; empty uses GetDefaultAgentTokenDirectory().
    void SetTokenDirectory(std::string Directory);

    // Opens the connection and sends `agent.auth`; false (with GetLastError) when either step fails.
    [[nodiscard]] bool Connect(u16 Port, std::string_view Host = "127.0.0.1");
    // Connects to the newest running engine announced in the token directory (ListAnnouncedAgentPorts), skipping
    // files a crashed engine left; false (with GetLastError) when no engine is running. `plana --connect-running`.
    [[nodiscard]] bool ConnectToRunningEngine();
    // Opens the TCP connection only. The server answers nothing but `agent.auth` on it (protocol tests).
    [[nodiscard]] bool ConnectUnauthenticated(u16 Port, std::string_view Host = "127.0.0.1");
    void Disconnect();

    [[nodiscard]] const std::string& GetLastError() const noexcept;

    [[nodiscard]] bool IsConnected() const noexcept;

    // Sends one JSON-RPC line and returns the response line (empty for a notification, which gets none). Not
    // connected is Refused, a send or receive that fails IoFailed (the connection is closed then).
    [[nodiscard]] core::Result<std::string> SendRawRequest(std::string_view RequestJsonLine);

    // Calls Method and returns the parsed JSON-RPC response (its "result" or "error"); an unparseable one is
    // InvalidData.
    [[nodiscard]] core::Result<core::Json> Call(std::string_view Method, const core::Json& Params);

private:
    // Sends `agent.auth` on the open connection; disconnects (with GetLastError) when it is not accepted.
    [[nodiscard]] bool Authenticate(std::string_view Token);

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent
