#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/Process.h"

namespace plana::agent {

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

[[nodiscard]] std::vector<std::string> ReplaceSceneArgument(
    std::vector<std::string> Arguments,
    std::string_view ScenePath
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
