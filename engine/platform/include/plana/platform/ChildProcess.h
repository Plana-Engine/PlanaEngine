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

    [[nodiscard]] core::Result<void> Start(const ProcessLaunchRequest& Request, std::string_view WorkingDirectory);

    // Waits while the child is behind with reading.
    [[nodiscard]] bool Write(std::string_view Data);
    [[nodiscard]] bool WriteLine(std::string_view Line);
    void CloseInput();

    std::vector<std::string> TakeOutputLines();
    std::vector<std::string> TakeErrorLines();

    [[nodiscard]] bool IsRunning();
    [[nodiscard]] std::optional<i32> GetExitCode();

    void Terminate();

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

// Runs a program that needs no input and blocks until it ends. Fails with the last line it wrote to stderr when its
// exit code is not 0, and with ErrorCode::Cancelled, killing it, when Stop is requested. WhileRunning is called about
// every 10 ms.
[[nodiscard]] core::Result<void> RunToEnd(
    const ProcessLaunchRequest& Request,
    std::string_view WorkingDirectory,
    const std::stop_token& Stop,
    const std::function<void()>& WhileRunning = {}
);

}  // namespace plana::platform
