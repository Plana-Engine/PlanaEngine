#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::agent {

// Loopback TCP JSON-RPC 2.0 client of AgentIpcServer, for tests that drive engines over the wire (agents reach a
// running engine through scripts/plana_mcp.py). Connect authenticates with the server's token (discovery order in
// AgentAuth.h).
class AgentIpcClient {
public:
    AgentIpcClient();
    ~AgentIpcClient();

    AgentIpcClient(const AgentIpcClient&) = delete;
    AgentIpcClient& operator=(const AgentIpcClient&) = delete;

    // Token sent by Connect instead of PLANA_AGENT_TOKEN / the token file.
    void SetAuthToken(std::string Token);
    // Directory searched for `<port>.token`; empty uses GetDefaultAgentTokenDirectory().
    void SetTokenDirectory(std::string Directory);

    // Opens the connection and sends `agent.auth`; the error says which step failed (no token is NotFound, a token
    // the server rejects Refused).
    [[nodiscard]] core::Result<void> Connect(u16 Port, std::string_view Host = "127.0.0.1");
    // Opens the TCP connection only. The server answers nothing but `agent.auth` on it (protocol tests).
    [[nodiscard]] core::Result<void> ConnectUnauthenticated(u16 Port, std::string_view Host = "127.0.0.1");
    void Disconnect();

    [[nodiscard]] bool IsConnected() const noexcept;

    // Sends one JSON-RPC line and returns the response line (empty for a notification, which gets none). Not
    // connected is Refused, a send or receive that fails IoFailed (the connection is closed then).
    [[nodiscard]] core::Result<std::string> SendRawRequest(std::string_view RequestJsonLine);

    // Calls Method and returns the parsed JSON-RPC response (its "result" or "error"); an unparseable one is
    // InvalidData.
    [[nodiscard]] core::Result<core::Json> Call(std::string_view Method, const core::Json& Params);

private:
    // Sends `agent.auth` on the open connection; disconnects when it is not accepted.
    [[nodiscard]] core::Result<void> Authenticate(std::string_view Token);

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent
