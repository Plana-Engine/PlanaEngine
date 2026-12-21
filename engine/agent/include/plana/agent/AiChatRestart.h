#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/Process.h"

namespace plana::agent {

struct AiChatRebuildResult {
    i32 ExitCode = 0;
    f64 BuildSec = 0.0;
    // The build wrote the engine's executable again, so only a restart runs the new code.
    bool EngineChanged = false;
    std::string LogTail;
};

// Builds an engine executable while it runs. Owner-thread only: poll TakeResult. Destroying it ends the build.
class AiChatRebuild {
public:
    // RepositoryRoot holds `scripts/`; LogPath gets the build output.
    [[nodiscard]] core::Result<void> Start(
        const std::filesystem::path& RepositoryRoot,
        std::string_view BuildDirectory,
        const std::filesystem::path& Executable,
        const std::filesystem::path& LogPath
    );
    // The outcome, once, after the build ended.
    [[nodiscard]] std::optional<AiChatRebuildResult> TakeResult();

private:
    platform::ChildProcess Build;
    std::filesystem::path Executable;
    std::filesystem::path LogPath;
    std::filesystem::file_time_type ExecutableTime;
    std::chrono::steady_clock::time_point StartTime;
};

// What the AI reads when the build failed (the game went on with the code it had), and when the new game code was
// swapped into the running engine in SwapMs.
[[nodiscard]] std::string BuildAiChatBuildFailedMessage(const AiChatRebuildResult& Build);
[[nodiscard]] std::string BuildAiChatSwapMessage(
    const AiChatRebuildResult& Build,
    f64 SwapMs,
    const std::vector<std::string>& Dropped
);

struct AiChatRestartPlan {
    std::uint32_t WaitProcessId = 0;
    std::string BuildDirectory;
    std::vector<std::string> Targets;
    std::string Executable;
    std::vector<std::string> Arguments;
    std::string WorkingDirectory;
    std::string LogPath;
    std::string ResultPath;
    std::string ScenePath;
    std::string FastRestartPath;
    std::vector<std::string> PersonMessages;
};

// Arguments without Flag and its value, then Flag Value at the end unless Value is empty.
[[nodiscard]] std::vector<std::string> ReplaceFlagArgument(
    std::vector<std::string> Arguments,
    std::string_view Flag,
    std::string_view Value
);

// CMake targets that rebuild an executable named ExecutableStem (no extension) and the MCP bridge `plana`.
// The `plana` executable is built by target `plana_cli`; every other executable's target has its file name.
[[nodiscard]] std::vector<std::string> RebuildTargetsForExecutable(std::string_view ExecutableStem);

[[nodiscard]] std::string FindBuildDirectory(std::string_view Start);

[[nodiscard]] core::Result<void> WriteAiChatRestartPlan(std::string_view PlanPath, const AiChatRestartPlan& Plan);

// Command that runs the restart script on PlanPath: `scripts/dev/rebuild_and_restart.ps1` through PowerShell on
// Windows, `scripts/dev/rebuild_and_restart.sh` through sh elsewhere. RepositoryRoot holds `scripts/`.
[[nodiscard]] platform::ProcessLaunchRequest BuildRebuildRestartLaunchRequest(
    std::string_view RepositoryRoot,
    std::string_view PlanPath
);

struct AiChatRestartInfo {
    i32 BuildExitCode = 0;
    std::string ScenePath;
    std::string FastRestartPath;
    f64 BuildSec = 0.0;
    i64 LaunchedUnixMs = 0;
    f64 StartSec = 0.0;
    f64 RestoreMs = 0.0;
    std::vector<std::string> Dropped;
    std::string RestoreError;
    std::string BuildLogTail;
    bool EngineStopped = false;
    std::vector<std::string> PersonMessages;
};

[[nodiscard]] std::optional<AiChatRestartInfo> TakeAiChatRestartResult(std::string_view PlanPath);

[[nodiscard]] std::string BuildAiChatRestartMessage(const AiChatRestartInfo& Info);

}  // namespace plana::agent
