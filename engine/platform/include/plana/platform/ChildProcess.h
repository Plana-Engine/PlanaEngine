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

// Finds an executable by name the way a shell would: an absolute or relative path that exists is returned as is,
// otherwise each PATH directory is searched (on Windows also with `.exe`, `.cmd` and `.bat`). Empty when not found.
[[nodiscard]] std::string FindExecutableOnPath(std::string_view Name);

// A child process whose stdin, stdout and stderr this process owns. Output is read on background threads and
// handed out as complete lines; the child is killed when this object is destroyed (on Windows also when this
// process dies, through a kill-on-close job object). Windows `.cmd`/`.bat` scripts run through `cmd.exe`.
class ChildProcess {
public:
    ChildProcess();
    ~ChildProcess();

    ChildProcess(const ChildProcess&) = delete;
    ChildProcess& operator=(const ChildProcess&) = delete;

    // Starts Request in WorkingDirectory (empty = this process's current directory). Refused when already running,
    // InvalidData for an empty executable path, IoFailed when the OS cannot start it.
    [[nodiscard]] core::Result<void> Start(const ProcessLaunchRequest& Request, std::string_view WorkingDirectory);

    // Writes Line plus '\n' to the child's stdin. False when the child is not running or the pipe is closed.
    [[nodiscard]] bool WriteLine(std::string_view Line);
    // Closes the child's stdin (end of input).
    void CloseInput();

    // Complete stdout lines received since the last call, without the trailing "\n" or "\r\n". After the child exits
    // a final line without a newline is returned too.
    [[nodiscard]] std::vector<std::string> TakeOutputLines();
    // Complete stderr lines received since the last call (same rules as TakeOutputLines).
    [[nodiscard]] std::vector<std::string> TakeErrorLines();

    [[nodiscard]] bool IsRunning();
    // Exit code once the child has exited and both output pipes are drained; nullopt while it runs.
    [[nodiscard]] std::optional<i32> GetExitCode();

    // Kills the child (if running), joins the reader threads and releases every handle.
    void Terminate();

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::platform
