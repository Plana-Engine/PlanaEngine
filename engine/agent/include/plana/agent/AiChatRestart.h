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

// What the rebuild-and-restart script does after the engine quits (`engine_rebuild_restart` from the DevTools AI
// chat): wait for WaitProcessId to exit (stopping it when it has not exited after a minute, so its executable can be
// relinked), run `cmake --build BuildDirectory --target Targets...` with its output in LogPath, write
// {"build_exit_code": N, "engine_stopped": B, "build_sec": S, "launched_unix_ms": T} to ResultPath, then start
// Executable with Arguments again (also after a failed build, so the previous executable comes back). Stored as JSON
// (`restart_plan.json`) for the script.
struct AiChatRestartPlan {
    std::uint32_t WaitProcessId = 0;
    std::string BuildDirectory;
    std::vector<std::string> Targets;
    std::string Executable;
    std::vector<std::string> Arguments;
    std::string WorkingDirectory;
    std::string LogPath;
    std::string ResultPath;
    // Scene the restarted engine opens, repeated in the result message: put in Arguments as `--scene` when it starts
    // from its file (FastRestartPath empty).
    std::string ScenePath;
    // The Fast Restart file (Runtime::WriteFastRestart) the restarted engine loads in place of ScenePath, so the game
    // goes on where it was; empty starts ScenePath from its file.
    std::string FastRestartPath;
    // Messages the person sent while the AI worked, not yet answered: the restarted chat sends them after the result.
    std::vector<std::string> PersonMessages;
};

// Arguments with every `--scene <path>` pair removed and, when ScenePath is not empty, `--scene ScenePath` added.
[[nodiscard]] std::vector<std::string> ReplaceSceneArgument(
    std::vector<std::string> Arguments,
    std::string_view ScenePath
);

// CMake targets that rebuild an executable named ExecutableStem (no extension) and the MCP bridge `plana`.
// The `plana` executable is built by target `plana_cli`; every other executable's target has its file name.
[[nodiscard]] std::vector<std::string> RebuildTargetsForExecutable(std::string_view ExecutableStem);

// Nearest directory at or above Start that holds CMakeCache.txt (the build tree of a running executable).
[[nodiscard]] std::string FindBuildDirectory(std::string_view Start);

[[nodiscard]] core::Result<void> WriteAiChatRestartPlan(std::string_view PlanPath, const AiChatRestartPlan& Plan);

// Command that runs the restart script on PlanPath: `scripts/rebuild_and_restart.ps1` through PowerShell on
// Windows, `scripts/rebuild_and_restart.sh` through sh elsewhere. RepositoryRoot holds `scripts/`.
[[nodiscard]] platform::ProcessLaunchRequest BuildRebuildRestartLaunchRequest(
    std::string_view RepositoryRoot,
    std::string_view PlanPath
);

struct AiChatRestartInfo {
    i32 BuildExitCode = 0;
    std::string ScenePath;
    // AiChatRestartPlan::FastRestartPath: the restarted engine loads it (empty: the scene starts from its file).
    std::string FastRestartPath;
    // Seconds the build took, and when the script started the engine again (Unix milliseconds; 0 when unknown).
    f64 BuildSec = 0.0;
    i64 LaunchedUnixMs = 0;
    // Filled by the host once it loaded FastRestartPath: seconds from the script starting the engine to the load,
    // the load's milliseconds, and what the new build could not take (Runtime::LoadFastRestart). A load that failed
    // leaves RestoreError, and the scene started from its file.
    f64 StartSec = 0.0;
    f64 RestoreMs = 0.0;
    std::vector<std::string> Dropped;
    std::string RestoreError;
    // Last lines of the build output (only kept when the build failed).
    std::string BuildLogTail;
    // The engine had not exited a minute after it quit, so the script stopped it.
    bool EngineStopped = false;
    // AiChatRestartPlan::PersonMessages, to send after the result.
    std::vector<std::string> PersonMessages;
};

// Reads and deletes the result the script left for the restarted engine (ResultPath next to the plan, plus the
// plan's scene and log). nullopt when there is no pending result.
[[nodiscard]] std::optional<AiChatRestartInfo> TakeAiChatRestartResult(std::string_view PlanPath);

// The first chat message after a restart: tells the AI whether the build worked (with the compiler output tail on a
// failure so it can fix it), whether the game went on where it was and what did not carry over, and the times taken.
[[nodiscard]] std::string BuildAiChatRestartMessage(const AiChatRestartInfo& Info);

}  // namespace plana::agent
