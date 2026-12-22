#pragma once

#include <iosfwd>
#include <string>
#include <string_view>

#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::agent {

class McpServerBridge {
public:
    explicit McpServerBridge(AgentDispatcher& InDispatcher);

    [[nodiscard]] core::Json HandleMessage(const core::Json& Message);

    [[nodiscard]] std::string HandleMessageText(std::string_view MessageText);

    [[nodiscard]] core::Json DescribeServer() const;

    i32 RunStreamLoop(std::istream& Input, std::ostream& Output);

private:
    [[nodiscard]] core::Json HandleInitialize(const core::Json& Id, const core::Json& Params) const;
    [[nodiscard]] core::Json HandleToolsList(const core::Json& Id) const;
    [[nodiscard]] core::Json HandleToolsCall(const core::Json& Id, const core::Json& Params);

    [[nodiscard]] core::Json BuildToolList() const;

    // Puts what the log warned about since the last answer into Answer, so the AI sees it without asking.
    void AddNewProblems(core::Json& Answer);

    AgentDispatcher& Dispatcher;
    u64 LogSequenceSeen = 0;
};

}  // namespace plana::agent
