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

// Runs one engine process for Args (already composed, without the executable name) and returns its exit code
// (--help lists what each one means).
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
