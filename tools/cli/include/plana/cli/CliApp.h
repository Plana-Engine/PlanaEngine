#pragma once

#include <span>
#include <string_view>

#include "plana/core/Types.h"
#include "plana/runtime/GameProjectConfig.h"

namespace plana::gameplay {
class IGameModule;
}

namespace plana::runtime {
class GameLibrary;
}

namespace plana::cli {

// Runs one engine process for Args (already composed, without the executable name) and returns its exit code:
// 0 ok, 1 runtime failure, 2 bad arguments, 3 golden mismatch, 4 Vulkan validation messages, 5 failed RPC (an error,
// or a result with "passed": false such as a playtest that did not reach its goal).
// GameModule and Project are the game's (nullptr and the defaults: plana.exe without a game). Library: the DLL
// GameModule comes from, null when it is linked into the executable.
[[nodiscard]] i32 RunCli(
    std::span<const std::string_view> Args,
    gameplay::IGameModule* GameModule = nullptr,
    const runtime::GameProjectConfig& Project = {},
    runtime::GameLibrary* Library = nullptr
);

[[nodiscard]] i32 RunMain(
    i32 Argc,
    char** Argv,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project,
    runtime::GameLibrary* Library = nullptr
);

}  // namespace plana::cli
