#pragma once

#include <cstdio>
#include <exception>
#include <string_view>
#include <utility>

#include "plana/core/Types.h"

namespace plana::core {

// Writes `[FATAL][<Name>] Unhandled exception: <What>` (or `... unknown exception` when What is null) to Out.
// Uses only stdio so the fatal path cannot throw or allocate again.
inline void WriteEntryPointFatal(std::string_view Name, const char* What, std::FILE* Out) noexcept {
    std::fputs("[FATAL][", Out);
    std::fwrite(Name.data(), 1, Name.size(), Out);
    if (What != nullptr) {
        std::fputs("] Unhandled exception: ", Out);
        std::fputs(What, Out);
        std::fputs("\n", Out);
    } else {
        std::fputs("] Unhandled unknown exception\n", Out);
    }
}

// Runs a process entry point's body (a tool's main, launch::RunGame, cli::RunMain) and returns its exit code.
// Engine code never throws on purpose (AGENTS exception-boundary), so an exception escaping Body comes from the
// standard library or a third-party call; it becomes one [FATAL][Name] line on stderr and exit code 1.
template <typename BodyFunction>
[[nodiscard]] i32 RunEntryPoint(std::string_view Name, BodyFunction&& Body) noexcept {
    try {
        return std::forward<BodyFunction>(Body)();
    } catch (const std::exception& Ex) {
        WriteEntryPointFatal(Name, Ex.what(), stderr);
    } catch (...) {
        WriteEntryPointFatal(Name, nullptr, stderr);
    }
    return 1;
}

}  // namespace plana::core
