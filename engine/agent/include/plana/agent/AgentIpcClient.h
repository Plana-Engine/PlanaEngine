#pragma once

#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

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
    // Opens the TCP connection only. The server answers nothing but `agent.auth` on it (protocol tests).
    [[nodiscard]] bool ConnectUnauthenticated(u16 Port, std::string_view Host = "127.0.0.1");
    void Disconnect();

    [[nodiscard]] const std::string& GetLastError() const noexcept;

    [[nodiscard]] bool IsConnected() const noexcept;

    [[nodiscard]] bool SendRawRequest(
        std::string_view RequestJsonLine,
        std::string& OutResponseJson,
        std::string& OutError
    );

    [[nodiscard]] bool Call(
        std::string_view Method,
        const nlohmann::json& Params,
        nlohmann::json& OutResponse,
        std::string& OutError
    );

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent
