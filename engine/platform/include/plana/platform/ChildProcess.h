#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/Process.h"

namespace plana::platform {

[[nodiscard]] std::string FindExecutableOnPath(std::string_view Name);

class ChildProcess {
public:
    ChildProcess();
    ~ChildProcess();

    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;

    [[nodiscard]] core::Result<void> Start(const ProcessLaunchOptions& Options, std::string_view WorkingDirectory);

    // Waits while the child is behind with reading.
    [[nodiscard]] bool Write(std::string_view Data);
    [[nodiscard]] bool WriteLine(std::string_view Line);
    void CloseInput();

    std::vector<std::string> TakeOutputLines();
    std::vector<std::string> TakeErrorLines();

    [[nodiscard]] bool IsRunning();
    [[nodiscard]] std::optional<i32> TryGetExitCode();

    void Terminate();

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

struct FinishedProcess {
    i32 ExitCode = 0;
    std::vector<std::string> OutputLines;
    std::vector<std::string> ErrorLines;
};

// Runs a program that needs no input and blocks until it ends. Fails with ErrorCode::Cancelled, killing it, when Stop
// is requested. WhileRunning is called about every 10 ms.
[[nodiscard]] core::Result<FinishedProcess> RunProcess(
    const ProcessLaunchOptions& Options,
    std::string_view WorkingDirectory,
    const std::stop_token& Stop = {},
    const std::function<void()>& WhileRunning = {}
);

// As RunProcess, and an exit code that is not 0 fails with the last line the program wrote to stderr.
[[nodiscard]] core::Result<void> RunToEnd(
    const ProcessLaunchOptions& Options,
    std::string_view WorkingDirectory,
    const std::stop_token& Stop,
    const std::function<void()>& WhileRunning = {}
);

}  // namespace plana::platform
