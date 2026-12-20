#pragma once

#include <string>
#include <string_view>

#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::agent {

// The JSON-RPC 2.0 entry point of one agent session: every request it takes runs a command of the registry as that
// agent. Transport-agnostic; must be used on the Runtime owner thread, like the registry.
class AgentDispatcher {
public:
    AgentDispatcher(EditorCommandRegistry& InCommands, std::string InSessionId);

    [[nodiscard]] EditorCommandRegistry& GetCommands() const noexcept {
        return Commands;
    }

    [[nodiscard]] core::Json ExecuteRequest(const core::Json& Request);

    [[nodiscard]] std::string ExecuteRequestText(std::string_view RawJsonText);

    [[nodiscard]] core::Result<core::Json> InvokeMethod(
        std::string_view Method,
        const core::Json& Params,
        i32* OutRpcErrorCode = nullptr
    );

private:
    EditorCommandRegistry& Commands;
    EditSource Source;
};

}  // namespace plana::agent
