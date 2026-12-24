#pragma once

#include <memory>
#include <optional>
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

struct FinishedProcess {
    i32 ExitCode = 0;
    std::vector<std::string> OutputLines;
    std::vector<std::string> ErrorLines;
};

// Starts the program without input and returns once it ended.
[[nodiscard]] core::Result<FinishedProcess> RunProcess(
    const ProcessLaunchRequest& Request,
    std::string_view WorkingDirectory
);

}  // namespace plana::platform
