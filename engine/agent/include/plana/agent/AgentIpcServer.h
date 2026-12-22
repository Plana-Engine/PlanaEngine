#pragma once

#include <memory>
#include <string>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::agent {

class EditorCommandRegistry;

struct AgentIpcServerConfig {
    u16 Port = 0;
    bool AutoAttachFrameHook = true;
    std::string AuthToken{};
    std::string TokenDirectory{};
    bool WriteTokenFile = true;
};

class AgentIpcServer {
public:
    AgentIpcServer(EditorCommandRegistry& InCommands, std::string SessionId);
    ~AgentIpcServer();

    AgentIpcServer(const AgentIpcServer&) = delete;
    AgentIpcServer& operator=(const AgentIpcServer&) = delete;

    [[nodiscard]] core::Result<void> Start(const AgentIpcServerConfig& Config = {});
    void Stop();

    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] u16 GetBoundPort() const noexcept;
    [[nodiscard]] const std::string& GetAuthToken() const noexcept;
    [[nodiscard]] std::string GetTokenFilePath() const;

    u32 ProcessPendingRequests();

    u32 WaitAndProcessRequests(u32 TimeoutMs = 50);

    void ServeUntilShutdown();

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent
