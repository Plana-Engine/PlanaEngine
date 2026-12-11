#pragma once

#include <iosfwd>
#include <vector>

#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::agent {

class AgentIpcClient;

// What the remote bridge does when a tool call finds its client disconnected.
enum class McpReconnect : u8 {
    Never,  // the call fails (`--connect-port`: one engine, named by its port)
    RunningEngine,  // AgentIpcClient::ConnectToRunningEngine first (`--connect-running`), so a restarted engine is
                    // found
};

// Standard Model Context Protocol (MCP) JSON-RPC 2.0 Server Bridge.
// Supports both in-process Runtime execution (via AgentDispatcher) and remote IPC forwarding (via
// AgentIpcClient) over newline-delimited stdio or Content-Length framed streams.
class McpServerBridge {
public:
    explicit McpServerBridge(AgentDispatcher& InDispatcher);
    McpServerBridge(AgentIpcClient& InRemoteClient, McpReconnect InReconnect);

    // Processes a single MCP JSON-RPC 2.0 message; returns null json for notifications.
    [[nodiscard]] core::Json HandleMessage(const core::Json& Message);

    // Runs synchronous stdio / stream loop until EOF or shutdown.
    i32 RunStreamLoop(std::istream& Input, std::ostream& Output);

private:
    [[nodiscard]] core::Json HandleInitialize(const core::Json& Id, const core::Json& Params);
    [[nodiscard]] core::Json HandleToolsList(const core::Json& Id) const;
    [[nodiscard]] core::Json HandleToolsCall(const core::Json& Id, const core::Json& Params);

    AgentDispatcher* LocalDispatcher = nullptr;
    AgentIpcClient* RemoteClient = nullptr;
    McpReconnect Reconnect = McpReconnect::Never;
    std::vector<AgentToolSpecification> ToolCatalog;
    bool InitializedHandshake = false;
};

}  // namespace plana::agent
