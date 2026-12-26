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
    bool EngineChanged = false;
    std::string LogTail;
};

class AiChatRebuild {
public:
    // Made when the engine starts: a build that relinked the engine and then failed leaves a newer executable on disk,
    // and every later build has to be compared with the one that runs.
    explicit AiChatRebuild(std::filesystem::path InRunningExecutable);

    [[nodiscard]] core::Result<void> Start(
        const std::filesystem::path& RepositoryRoot,
        std::string_view BuildDirectory,
        const std::filesystem::path& LogPath
    );
    [[nodiscard]] std::optional<AiChatRebuildResult> TakeResult();
    // Ends the build that runs, if any; it has no result.
    void Cancel();

private:
    platform::ChildProcess Build;
    std::filesystem::path RunningExecutable;
    std::filesystem::file_time_type RunningExecutableTime;
    std::filesystem::path LogPath;
    std::chrono::steady_clock::time_point StartTime;
};

[[nodiscard]] std::string BuildAiChatBuildFailedMessage(const AiChatRebuildResult& Build);
[[nodiscard]] std::string BuildAiChatSwapFailedMessage(std::string_view Reason);
[[nodiscard]] std::string BuildAiChatSwapMessage(
    const AiChatRebuildResult& Build,
    f64 SwapMs,
    const std::vector<std::string>& Dropped
);

// ReportPath: the crash handler's text report; empty when there is none.
[[nodiscard]] std::string BuildAiChatCrashMessage(std::string_view ReportPath);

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

[[nodiscard]] std::vector<std::string> ReplaceFlagArgument(
    std::vector<std::string> Arguments,
    std::string_view Flag,
    std::string_view Value
);

[[nodiscard]] std::vector<std::string> RebuildTargetsForExecutable(std::string_view ExecutableStem);

[[nodiscard]] std::string FindBuildDirectory(std::string_view Start);

[[nodiscard]] core::Result<void> WriteAiChatRestartPlan(std::string_view PlanPath, const AiChatRestartPlan& Plan);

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

[[nodiscard]] core::Result<std::optional<AiChatRestartInfo>> TakeAiChatRestartResult(std::string_view PlanPath);

[[nodiscard]] std::string BuildAiChatRestartMessage(const AiChatRestartInfo& Info);

}  // namespace plana::agent
