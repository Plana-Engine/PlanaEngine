#pragma once

#include <string>
#include <string_view>
#include <utility>

#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/world/World.h"

namespace plana::test {

[[nodiscard]] inline bool InvokeTool(
    agent::AgentDispatcher& Dispatcher,
    std::string_view Method,
    const core::Json& Params,
    core::Json& OutResult,
    i32& OutRpcErrorCode,
    std::string& OutMessage
) {
    core::Result<core::Json> Called = Dispatcher.InvokeMethod(Method, Params, &OutRpcErrorCode);
    if (!Called) {
        OutMessage = std::move(Called).error().Message;
        return false;
    }
    OutResult = *std::move(Called);
    return true;
}

[[nodiscard]] inline std::string UuidOfNamed(const world::World& SourceWorld, std::string_view Name) {
    return SourceWorld.GetUuid(SourceWorld.FindEntityByName(Name)).ToString();
}

}  // namespace plana::test
