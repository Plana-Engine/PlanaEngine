#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"

namespace plana::platform {

// A process to start: absolute or working-directory-relative executable path plus its arguments
// (without argv[0]).
struct ProcessLaunchRequest {
    std::string ExecutablePath;
    std::vector<std::string> Arguments;
};

// Quotes one argument so CommandLineToArgvW / the MSVC CRT parse it back unchanged.
[[nodiscard]] std::string QuoteWindowsCommandLineArgument(std::string_view Argument);
// Full Windows command line: quoted executable path followed by every quoted argument.
[[nodiscard]] std::string BuildWindowsCommandLine(const ProcessLaunchRequest& Request);

// Id of this process (GetCurrentProcessId / getpid).
[[nodiscard]] std::uint32_t GetCurrentProcessIdentifier() noexcept;
// Absolute path of this process's executable (UTF-8).
[[nodiscard]] std::string GetCurrentExecutablePath();
// Arguments this process was started with, without argv[0] (UTF-8).
[[nodiscard]] std::vector<std::string> GetCurrentProcessArguments();
// Value of an environment variable, or empty when it is not set (_dupenv_s on Windows, getenv elsewhere).
[[nodiscard]] std::string ReadEnvironmentVariable(std::string_view Name);

// Starts Request as an independent process in the current working directory and returns without
// waiting. The child inherits this process's stdin/stdout/stderr, so a launcher that redirected this
// process's output keeps capturing the successor's log, and no other handle (Windows): a socket or file
// this process closes is closed, whatever the child does.
// InvalidData for an empty executable path, IoFailed when the OS cannot start it.
[[nodiscard]] core::Result<void> LaunchDetachedProcess(const ProcessLaunchRequest& Request);

}  // namespace plana::platform
