#pragma once

#include <memory>
#include <string>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

class AgentDispatcher;

struct AgentIpcServerConfig {
    u16 Port = 0;
    bool AutoAttachFrameHook = true;
    std::string AuthToken{};
    std::string TokenDirectory{};
    bool WriteTokenFile = true;
};

// Instance-owned loopback TCP JSON-RPC 2.0 server (127.0.0.1:<Port>).
// Buffers incoming socket requests and executes them deterministically on the Runtime owner thread.
// Each connection must authenticate first (`agent.auth` with the server token, see AgentAuth.h); HTTP requests
// and any other first message close the connection without running an RPC.
class AgentIpcServer {
public:
    explicit AgentIpcServer(runtime::Runtime& InRuntime);
    ~AgentIpcServer();

    AgentIpcServer(const AgentIpcServer&) = delete;
    AgentIpcServer& operator=(const AgentIpcServer&) = delete;

    [[nodiscard]] core::Result<void> Start(const AgentIpcServerConfig& Config = {});
    void Stop();

    [[nodiscard]] bool IsRunning() const noexcept;
    [[nodiscard]] u16 GetBoundPort() const noexcept;
    [[nodiscard]] const std::string& GetAuthToken() const noexcept;
    [[nodiscard]] std::string GetTokenFilePath() const;

    // Executes all currently queued JSON-RPC requests on the calling (Runtime owner) thread.
    u32 ProcessPendingRequests();

    // Blocks the calling (Runtime owner) thread until at least one RPC batch is processed, timeout
    // elapses, or shutdown is requested.
    u32 WaitAndProcessRequests(u32 TimeoutMs = 50);

    // Serves headless RPC requests on the calling thread until `engine_quit` or Platform quit.
    void ServeUntilShutdown();

    [[nodiscard]] AgentDispatcher& GetDispatcher() noexcept;
    [[nodiscard]] const AgentDispatcher& GetDispatcher() const noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::agent
