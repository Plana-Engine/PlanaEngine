#include "plana/agent/AiChatRestart.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"

namespace plana::agent {

namespace {

constexpr std::size_t MaxLogTailLines = 60;
constexpr std::size_t MaxLogTailCharacters = 6000;

[[nodiscard]] std::optional<core::Json> ReadJsonFile(const std::filesystem::path& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    if (!Stream.is_open()) {
        return std::nullopt;
    }
    std::stringstream Text;
    Text << Stream.rdbuf();
    core::Json Root = core::Json::Parse(Text.str()).value_or(core::Json());
    if (!Root.IsObject()) {
        return std::nullopt;
    }
    return std::optional<core::Json>{std::in_place, std::move(Root)};
}

[[nodiscard]] std::string ReadLogTail(const std::filesystem::path& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    if (!Stream.is_open()) {
        return {};
    }
    const std::string Data((std::istreambuf_iterator<char>(Stream)), std::istreambuf_iterator<char>());
    std::size_t Start = Data.size();
    std::size_t Lines = 0;
    while (Start > 0 && Lines <= MaxLogTailLines && Data.size() - Start < MaxLogTailCharacters) {
        --Start;
        if (Data[Start] == '\n') {
            ++Lines;
        }
    }
    if (Start > 0) {
        ++Start;
    }
    std::string Tail = Data.substr(Start);
    std::erase(Tail, '\r');
    return Tail;
}

#if defined(_WIN32)
[[nodiscard]] core::Result<void> SetRunningExecutableAside(const std::filesystem::path& Executable) {
    const std::string Prefix = platform::PathToUtf8(Executable.filename()) + ".running_";
    std::error_code Ignored;
    for (const std::filesystem::directory_entry& Entry :
         std::filesystem::directory_iterator(Executable.parent_path(), Ignored)) {
        if (platform::PathToUtf8(Entry.path().filename()).starts_with(Prefix)) {
            std::filesystem::remove(Entry.path(), Ignored);
        }
    }
    const std::filesystem::path Aside =
        Executable.parent_path() / std::format("{}{}", Prefix, platform::GetCurrentProcessIdentifier());
    std::error_code Error;
    if (std::filesystem::exists(Aside, Error)) {
        return {};
    }
    std::filesystem::rename(Executable, Aside, Error);
    if (!Error) {
        std::filesystem::copy_file(Aside, Executable, Error);
    }
    if (Error) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format(
                "the running executable '{}' cannot be moved out of the build's way (error {})",
                platform::PathToUtf8(Executable),
                Error.value()
            )
        );
    }
    return {};
}
#endif

// Written by cmake/RebuildCommand.cmake.
[[nodiscard]] core::Result<platform::ProcessLaunchRequest> ReadRebuildCommand(const std::filesystem::path& File) {
    const core::Result<std::string> Text = platform::ReadFileText(File);
    if (!Text) {
        return core::Fail(Text.error().WithContext("the build folder does not say how to build it"));
    }
    std::istringstream Lines(*Text);
    platform::ProcessLaunchRequest Request;
    std::getline(Lines, Request.ExecutablePath);
    for (std::string Argument; std::getline(Lines, Argument);) {
        Request.Arguments.push_back(std::move(Argument));
    }
#if defined(_WIN32)
    // Closing the Editor ends this build and every process it started; with its own PDB server, builds elsewhere go on.
    Request.Arguments.insert(
        std::ranges::find(Request.Arguments, "env") + 1,
        std::format("_MSPDBSRV_ENDPOINT_=plana_{}", platform::GetCurrentProcessIdentifier())
    );
#endif
    return Request;
}

[[nodiscard]] std::string DescribeDropped(const std::vector<std::string>& Dropped) {
    std::string Text = " (each starts at its default; set it again if it matters):";
    for (const std::string& Line : Dropped) {
        Text += "\n- " + Line;
    }
    Text += "\n";
    return Text;
}

}  // namespace

AiChatRebuild::AiChatRebuild(std::filesystem::path InRunningExecutable)
    : RunningExecutable(std::move(InRunningExecutable)) {
    std::error_code Error;
    RunningExecutableTime = std::filesystem::last_write_time(RunningExecutable, Error);
}

core::Result<void> AiChatRebuild::Start(
    const std::filesystem::path& RepositoryRoot,
    std::string_view BuildDirectory,
    const std::filesystem::path& InLogPath
) {
    LogPath = InLogPath;
    StartTime = std::chrono::steady_clock::now();
    std::error_code Error;
    std::filesystem::create_directories(LogPath.parent_path(), Error);
#if defined(_WIN32)
    if (core::Result<void> Aside = SetRunningExecutableAside(RunningExecutable); !Aside) {
        return Aside;
    }
#endif
    core::Result<platform::ProcessLaunchRequest> Request =
        ReadRebuildCommand(platform::Utf8ToPath(BuildDirectory) / "rebuild_command.txt");
    if (!Request) {
        return core::Fail(std::move(Request).error());
    }
    for (std::string& Target : RebuildTargetsForExecutable(platform::PathToUtf8(RunningExecutable.stem()))) {
        Request->Arguments.push_back(std::move(Target));
    }
    Log = std::ofstream(LogPath, std::ios::binary | std::ios::trunc);
    return Build.Start(*Request, platform::PathToUtf8(RepositoryRoot));
}

std::optional<AiChatRebuildResult> AiChatRebuild::TakeResult() {
    // Asked first: what the build wrote before it ended is then there to be taken.
    const std::optional<i32> ExitCode = Build.GetExitCode();
    for (const std::vector<std::string>& Lines : {Build.TakeOutputLines(), Build.TakeErrorLines()}) {
        for (const std::string& Line : Lines) {
            Log << platform::SystemTextToUtf8(Line) << '\n';
        }
    }
    if (!ExitCode.has_value()) {
        return std::nullopt;
    }
    Build.Terminate();
    Log.close();
    std::error_code Error;
    return AiChatRebuildResult{
        .ExitCode = *ExitCode,
        .BuildSec = std::chrono::duration<f64>(std::chrono::steady_clock::now() - StartTime).count(),
        .EngineChanged = std::filesystem::last_write_time(RunningExecutable, Error) != RunningExecutableTime,
        .LogTail = ReadLogTail(LogPath),
    };
}

std::string BuildAiChatBuildFailedMessage(const AiChatRebuildResult& Build) {
    return std::format(
        "The rebuild FAILED (exit code {}, {:.0f} s). The engine did not stop: the game goes on with the code it had. "
        "Fix the errors, then call engine_rebuild_restart again. End of the build output:\n{}",
        Build.ExitCode,
        Build.BuildSec,
        Build.LogTail.empty() ? std::string("(no build output)") : Build.LogTail
    );
}

std::string BuildAiChatSwapFailedMessage(std::string_view Reason) {
    return std::format(
        "The rebuild succeeded, but the running game could NOT take over the new game code: {}. The engine did not "
        "stop: the game goes on with the code it had. Fix this, then call engine_rebuild_restart again.",
        Reason
    );
}

std::string BuildAiChatSwapMessage(
    const AiChatRebuildResult& Build,
    f64 SwapMs,
    const std::vector<std::string>& Dropped
) {
    return std::format(
        "The rebuild succeeded and the running game took over the new game code without a restart; {} Check your "
        "change "
        "in the running game and tell the person the result. Times: build {:.1f} s, swap {:.0f} ms.",
        Dropped.empty()
            ? std::string("everything carried over.")
            : "it goes on where it was, except what this build could not take back" + DescribeDropped(Dropped),
        Build.BuildSec,
        SwapMs
    );
}

std::string BuildAiChatCrashMessage(std::string_view ReportPath) {
    constexpr usize MaxReportCharacters = 12000;
    std::string Report;
    if (!ReportPath.empty()) {
        if (const auto Bytes = platform::ReadFileBytes(platform::Utf8ToPath(ReportPath)); Bytes) {
            // The top of the callstack comes first.
            Report.assign(Bytes->begin(), Bytes->end());
            Report.resize(std::min(Report.size(), MaxReportCharacters));
        }
    }
    return std::format(
        "The Editor crashed and started again by itself; a reply of yours that was running was cut off. Find the "
        "cause in the code, starting from the crash report, fix it, call engine_rebuild_restart and tell the person "
        "what was wrong. When you cannot find the cause, say so and change nothing.\n{}",
        Report.empty() ? std::string("The crash left no report.")
                       : std::format("Crash report '{}':\n{}", ReportPath, Report)
    );
}

std::vector<std::string> ReplaceFlagArgument(
    std::vector<std::string> Arguments,
    std::string_view Flag,
    std::string_view Value
) {
    std::vector<std::string> Out;
    Out.reserve(Arguments.size() + 2u);
    for (std::size_t Index = 0; Index < Arguments.size(); ++Index) {
        if (Arguments[Index] == Flag) {
            ++Index;
            continue;
        }
        Out.push_back(std::move(Arguments[Index]));
    }
    if (!Value.empty()) {
        Out.emplace_back(Flag);
        Out.emplace_back(Value);
    }
    return Out;
}

std::vector<std::string> RebuildTargetsForExecutable(std::string_view ExecutableStem) {
    std::vector<std::string> Targets{"plana_cli"};
    if (!ExecutableStem.empty() && ExecutableStem != "plana") {
        Targets.insert(Targets.begin(), std::string(ExecutableStem));
    }
    return Targets;
}

std::string FindBuildDirectory(std::string_view Start) {
    std::error_code Error;
    for (std::filesystem::path Directory(Start); !Directory.empty(); Directory = Directory.parent_path()) {
        if (std::filesystem::is_regular_file(Directory / "CMakeCache.txt", Error)) {
            return Directory.string();
        }
        if (Directory == Directory.parent_path()) {
            break;
        }
    }
    return {};
}

core::Result<void> WriteAiChatRestartPlan(std::string_view PlanPath, const AiChatRestartPlan& Plan) {
    const platform::ProcessLaunchRequest Relaunch{.ExecutablePath = Plan.Executable, .Arguments = Plan.Arguments};
    std::string ArgumentLine = platform::BuildWindowsCommandLine(Relaunch);
    ArgumentLine.erase(0, platform::QuoteWindowsCommandLineArgument(Plan.Executable).size());
    if (!ArgumentLine.empty() && ArgumentLine.front() == ' ') {
        ArgumentLine.erase(0, 1);
    }
    const core::Json Root = {
        {"wait_process_id", Plan.WaitProcessId},
        {"build_directory", Plan.BuildDirectory},
        {"targets", Plan.Targets},
        {"executable", Plan.Executable},
        {"arguments", Plan.Arguments},
        {"argument_line", ArgumentLine},
        {"working_directory", Plan.WorkingDirectory},
        {"log_path", Plan.LogPath},
        {"result_path", Plan.ResultPath},
        {"scene_path", Plan.ScenePath},
        {"fast_restart_path", Plan.FastRestartPath},
        {"person_messages", Plan.PersonMessages},
    };
    const std::filesystem::path Path(PlanPath);
    std::error_code Error;
    if (Path.has_parent_path()) {
        std::filesystem::create_directories(Path.parent_path(), Error);
    }
    std::filesystem::remove(Plan.ResultPath, Error);
    std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
    if (!Stream.is_open()) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("cannot write restart plan '{}'", Path.string()));
    }
    Stream << core::ToCanonicalJsonText(Root);
    if (!Stream) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("failed writing restart plan '{}'", Path.string()));
    }
    return {};
}

platform::ProcessLaunchRequest BuildRebuildRestartLaunchRequest(
    std::string_view RepositoryRoot,
    std::string_view PlanPath
) {
    const std::filesystem::path Scripts = std::filesystem::path(RepositoryRoot) / "scripts" / "dev";
    platform::ProcessLaunchRequest Request;
#if defined(_WIN32)
    Request.ExecutablePath = platform::FindExecutableOnPath("powershell.exe");
    Request.Arguments = {
        "-NoProfile",
        "-ExecutionPolicy",
        "Bypass",
        "-File",
        (Scripts / "rebuild_and_restart.ps1").string(),
        "-PlanPath",
        std::string(PlanPath),
    };
#else
    Request.ExecutablePath = platform::FindExecutableOnPath("sh");
    Request.Arguments = {(Scripts / "rebuild_and_restart.sh").string(), std::string(PlanPath)};
#endif
    return Request;
}

std::optional<AiChatRestartInfo> TakeAiChatRestartResult(std::string_view PlanPath) {
    const std::optional<core::Json> Plan = ReadJsonFile(std::filesystem::path(PlanPath));
    if (!Plan.has_value()) {
        return std::nullopt;
    }
    core::JsonObjectReader PlanReader(*Plan, "restart plan", core::JsonObjectReader::UnknownKeys::Allow);
    std::string ResultPathText;
    std::string ScenePath;
    std::string FastRestartPath;
    std::string LogPath;
    std::vector<std::string> PersonMessages;
    PlanReader.Read("result_path", ResultPathText);
    PlanReader.Read("scene_path", ScenePath);
    PlanReader.Read("fast_restart_path", FastRestartPath);
    PlanReader.Read("log_path", LogPath);
    PlanReader.Read("person_messages", PersonMessages);
    if (!PlanReader.Finish() || ResultPathText.empty()) {
        return std::nullopt;
    }
    const std::filesystem::path ResultPath(ResultPathText);
    const std::optional<core::Json> Result = ReadJsonFile(ResultPath);
    if (!Result.has_value()) {
        return std::nullopt;
    }
    AiChatRestartInfo Info;
    Info.BuildExitCode = -1;
    core::JsonObjectReader ResultReader(*Result, "restart result");
    ResultReader.Read("build_exit_code", Info.BuildExitCode);
    ResultReader.Read("engine_stopped", Info.EngineStopped);
    ResultReader.Read("build_sec", Info.BuildSec);
    ResultReader.Read("launched_unix_ms", Info.LaunchedUnixMs);
    if (!ResultReader.Finish()) {
        Info.BuildExitCode = -1;
    }
    Info.ScenePath = std::move(ScenePath);
    Info.FastRestartPath = std::move(FastRestartPath);
    Info.PersonMessages = std::move(PersonMessages);
    if (Info.BuildExitCode != 0) {
        Info.BuildLogTail = ReadLogTail(std::filesystem::path(LogPath));
    }
    std::error_code Error;
    std::filesystem::remove(ResultPath, Error);
    std::filesystem::remove(std::filesystem::path(PlanPath), Error);
    return Info;
}

std::string BuildAiChatRestartMessage(const AiChatRestartInfo& Info) {
    const std::string Scene = Info.ScenePath.empty() ? std::string("an empty scene") : Info.ScenePath;
    std::string Where;
    if (Info.FastRestartPath.empty()) {
        Where = std::format("in {} (the scene starts from its saved file)", Scene);
    } else if (!Info.RestoreError.empty()) {
        Where = std::format(
            "in {}, which started from its saved file: the game could not go on where it was ({})",
            Scene,
            Info.RestoreError
        );
    } else if (Info.Dropped.empty()) {
        Where = std::format("in {} where the game was; everything carried over", Scene);
    } else {
        Where = std::format("in {} where the game was, except what this build could not take back", Scene);
        Where += DescribeDropped(Info.Dropped);
    }
    const std::string Times = std::format(
        " Times: build {:.0f} s, start {:.1f} s, restore {:.0f} ms.",
        Info.BuildSec,
        Info.StartSec,
        Info.RestoreMs
    );
    const std::string_view Stopped = Info.EngineStopped
        ? " The engine had not exited a minute after it quit, so the restart script stopped it (times in the "
          "rebuild log); tell the person, it is a bug to look into."
        : "";
    if (Info.BuildExitCode == 0) {
        return std::format(
            "The rebuild succeeded and the engine restarted {}. Check your change in the running game and tell the "
            "person the result.{}{}",
            Where,
            Times,
            Stopped
        );
    }
    return std::format(
        "The rebuild FAILED (exit code {}), so the previous executable restarted {}. Fix the errors, then call "
        "engine_rebuild_restart again.{}{} End of the build output:\n{}",
        Info.BuildExitCode,
        Where,
        Times,
        Stopped,
        Info.BuildLogTail.empty() ? std::string("(no build output)") : Info.BuildLogTail
    );
}

}  // namespace plana::agent
