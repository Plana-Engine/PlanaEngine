#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"

namespace plana::platform {

struct ProcessLaunchRequest {
    std::string ExecutablePath;
    std::vector<std::string> Arguments;
};

[[nodiscard]] std::string QuoteWindowsCommandLineArgument(std::string_view Argument);
[[nodiscard]] std::string BuildWindowsCommandLine(const ProcessLaunchRequest& Request);

[[nodiscard]] std::uint32_t GetCurrentProcessIdentifier() noexcept;
[[nodiscard]] std::string GetCurrentExecutablePath();
[[nodiscard]] std::vector<std::string> GetCurrentProcessArguments();
[[nodiscard]] std::string ReadEnvironmentVariable(std::string_view Name);

[[nodiscard]] core::Result<void> LaunchDetachedProcess(const ProcessLaunchRequest& Request);

}  // namespace plana::platform
