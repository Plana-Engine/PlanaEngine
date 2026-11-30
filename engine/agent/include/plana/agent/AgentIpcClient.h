#pragma once

#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::agent {

// Loopback TCP JSON-RPC 2.0 client for CLI attach, MCP remote bridging, and multi-instance tests.
class AgentIpcClient {
public:
    AgentIpcClient();
    ~AgentIpcClient();

    AgentIpcClient(const AgentIpcClient&) = delete;
    AgentIpcClient& operator=(const AgentIpcClient&) = delete;

    bool Connect(u16 Port, std::string_view Host = "127.0.0.1");
    void Disconnect();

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
