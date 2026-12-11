#pragma once

#include <iosfwd>
#include <string>
#include <string_view>

#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::agent {

// Standard Model Context Protocol (MCP) JSON-RPC 2.0 server over one AgentDispatcher: `plana --mcp` runs it on
// stdio, and AgentIpcServer answers MCP methods on its connections with it, which scripts/plana_mcp.py relays to.
// Other methods go to the dispatcher as plain agent RPCs.
class McpServerBridge {
public:
    explicit McpServerBridge(AgentDispatcher& InDispatcher);

    // Processes a single MCP JSON-RPC 2.0 message; returns null json for notifications.
    [[nodiscard]] core::Json HandleMessage(const core::Json& Message);

    // One message as text (an AgentIpcServer connection): MCP methods are answered here, anything else (agent RPCs,
    // batches) by the dispatcher's ExecuteRequestText. Empty for a notification.
    [[nodiscard]] std::string HandleMessageText(std::string_view MessageText);

    // What scripts/plana_mcp.py answers initialize and tools/list with while no engine runs: {instructions, tools}.
    [[nodiscard]] core::Json DescribeServer() const;

    // Runs synchronous stdio / stream loop until EOF or shutdown.
    i32 RunStreamLoop(std::istream& Input, std::ostream& Output);

private:
    [[nodiscard]] core::Json HandleInitialize(const core::Json& Id, const core::Json& Params) const;
    [[nodiscard]] core::Json HandleToolsList(const core::Json& Id) const;
    [[nodiscard]] core::Json HandleToolsCall(const core::Json& Id, const core::Json& Params);

    [[nodiscard]] core::Json BuildToolList() const;

    AgentDispatcher& Dispatcher;
};

}  // namespace plana::agent
