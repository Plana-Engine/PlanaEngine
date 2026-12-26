#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {

struct ProcessLaunchRequest {
    std::string ExecutablePath;
    std::vector<std::string> Arguments;
    // Windows: a console program started by a window program opens no console window of its own.
    bool HideConsole = false;
};

[[nodiscard]] std::string QuoteWindowsCommandLineArgument(std::string_view Argument);
[[nodiscard]] std::string BuildWindowsCommandLine(const ProcessLaunchRequest& Request);

[[nodiscard]] std::uint32_t GetCurrentProcessIdentifier() noexcept;
[[nodiscard]] std::string GetCurrentExecutablePath();
[[nodiscard]] std::vector<std::string> GetCurrentProcessArguments();
[[nodiscard]] std::string ReadEnvironmentVariable(std::string_view Name);

// Physical memory this process uses now; nullopt when the system does not tell.
[[nodiscard]] std::optional<std::uint64_t> GetProcessMemoryBytes();

// False when the process still runs after Timeout.
[[nodiscard]] bool WaitForProcessExit(std::uint32_t ProcessIdentifier, std::chrono::milliseconds Timeout);

[[nodiscard]] core::Result<void> LaunchProcess(const ProcessLaunchRequest& Request, u32* OutProcess = nullptr);

}  // namespace plana::platform
