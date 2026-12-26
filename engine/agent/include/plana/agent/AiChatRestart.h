#pragma once

#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/ChildProcess.h"

namespace plana::agent {

struct AiChatRebuildResult {
    i32 ExitCode = 0;
    f64 BuildSec = 0.0;
    bool EngineChanged = false;
    std::string LogTail;
};

// Where the file is that this engine was started from at Executable. A build moves it and puts another in its place, and
// a program running from that one would keep the next build from replacing it.
[[nodiscard]] std::filesystem::path FindRunningExecutable(const std::filesystem::path& Executable);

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
    std::ofstream Log;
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

[[nodiscard]] std::vector<std::string> ReplaceFlagArgument(
    std::vector<std::string> Arguments,
    std::string_view Flag,
    std::string_view Value
);

[[nodiscard]] std::vector<std::string> RebuildTargetsForExecutable(std::string_view ExecutableStem);

[[nodiscard]] std::string FindBuildDirectory(std::string_view Start);

// What the engine that quits leaves for the one that takes its place, and how that one came back.
struct AiChatRestart {
    std::string ScenePath;
    std::string FastRestartPath;
    f64 BuildSec = 0.0;
    i64 LaunchedUnixMs = 0;
    std::vector<std::string> PersonMessages;

    f64 StartSec = 0.0;
    f64 RestoreMs = 0.0;
    std::vector<std::string> Dropped;
    std::string RestoreError;
    bool EngineStopped = false;
};

[[nodiscard]] core::Result<void> WriteAiChatRestart(const std::filesystem::path& File, const AiChatRestart& Restart);

// Taken once: removes the file.
[[nodiscard]] std::optional<AiChatRestart> TakeAiChatRestart(const std::filesystem::path& File);

[[nodiscard]] std::string BuildAiChatRestartMessage(const AiChatRestart& Restart);

}  // namespace plana::agent
