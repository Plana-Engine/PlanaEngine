#pragma once

#include <iosfwd>
#include <nlohmann/json.hpp>
#include <vector>

#include "plana/agent/AgentDispatcher.h"

namespace plana::agent {

class AgentIpcClient;

// Standard Model Context Protocol (MCP) JSON-RPC 2.0 Server Bridge.
// Supports both in-process Runtime execution (via AgentDispatcher) and remote IPC forwarding (via
// AgentIpcClient) over newline-delimited stdio or Content-Length framed streams.
class McpServerBridge {
public:
    explicit McpServerBridge(AgentDispatcher& InDispatcher);
    explicit McpServerBridge(AgentIpcClient& InRemoteClient);

    // Processes a single MCP JSON-RPC 2.0 message; returns null json for notifications.
    [[nodiscard]] nlohmann::json HandleMessage(const nlohmann::json& Message);

    // Runs synchronous stdio / stream loop until EOF or shutdown.
    int RunStreamLoop(std::istream& Input, std::ostream& Output);

private:
    [[nodiscard]] nlohmann::json HandleInitialize(const nlohmann::json& Id,
                                                  const nlohmann::json& Params);
    [[nodiscard]] nlohmann::json HandleToolsList(const nlohmann::json& Id) const;
    [[nodiscard]] nlohmann::json HandleToolsCall(const nlohmann::json& Id,
                                                 const nlohmann::json& Params);

    AgentDispatcher* LocalDispatcher = nullptr;
    AgentIpcClient* RemoteClient = nullptr;
    std::vector<AgentToolSpec> ToolCatalog;
    bool InitializedHandshake = false;
};

}  // namespace plana::agent
