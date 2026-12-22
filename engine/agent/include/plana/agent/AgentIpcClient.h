#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::agent {

class AgentIpcClient {
public:
    AgentIpcClient();
    ~AgentIpcClient();

    AgentIpcClient(const AgentIpcClient&) = delete;
    AgentIpcClient& operator=(const AgentIpcClient&) = delete;

    void SetAuthToken(std::string Token);
    void SetTokenDirectory(std::string Directory);

    [[nodiscard]] core::Result<void> Connect(u16 Port, std::string_view Host = "127.0.0.1");
    [[nodiscard]] core::Result<void> ConnectUnauthenticated(u16 Port, std::string_view Host = "127.0.0.1");
    void Disconnect();

    [[nodiscard]] bool IsConnected() const noexcept;

    [[nodiscard]] core::Result<std::string> SendRawRequest(std::string_view RequestJsonLine);

    [[nodiscard]] core::Result<core::Json> Call(std::string_view Method, const core::Json& Params);

private:
    [[nodiscard]] core::Result<void> Authenticate(std::string_view Token);

    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent
