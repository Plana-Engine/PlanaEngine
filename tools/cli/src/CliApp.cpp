#include "plana/cli/CliApp.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "ScreenshotKey.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentIpcServer.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/McpServerBridge.h"
#include "plana/cli/MovieWriter.h"
#include "plana/core/AsciiText.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Result.h"
#include "plana/launch/Launch.h"
#include "plana/platform/CrashHandler.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Process.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/ShaderCooking.h"
#include "plana/rhi/Device.h"
#if defined(PLANA_BUILD_EDITOR)
#include "plana/editor/EditorApp.h"
#include "plana/editor/SceneHandoff.h"
#endif
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

namespace plana::cli {

namespace {

// Meanings are listed in CliApp.h.
enum class ExitCode : i32 {
    Ok = 0,
    RuntimeFailed = 1,
    BadArguments = 2,
    GoldenMismatch = 3,
    ValidationMessages = 4,
    RpcFailed = 5,
};

[[nodiscard]] core::Result<void> CheckModeIsInThisBuild([[maybe_unused]] const launch::LaunchOptions& Options) {
#if defined(PLANA_HEADLESS_ONLY)
    // --editor implies --window.
    if (Options.Mode == runtime::RuntimeMode::Window) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            "--window and --editor are unavailable when built with PLANA_HEADLESS_ONLY=ON"
        );
    }
#elif !defined(PLANA_BUILD_EDITOR)
    if (Options.LaunchEditor) {
        return core::Fail(
            core::ErrorCode::Unsupported,
            "--editor is unavailable when built with PLANA_BUILD_EDITOR=OFF"
        );
    }
#endif
    return {};
}

// The --rpc commands, then the lines of --rpc-file without blank lines and # comments.
[[nodiscard]] core::Result<std::vector<std::string>> ReadRpcCommands(const launch::LaunchOptions& Options) {
    std::vector<std::string> Commands = Options.InlineRpcCommands;
    if (Options.RpcFilePath.empty()) {
        return Commands;
    }
    std::ifstream Input(Options.RpcFilePath);
    if (!Input.is_open()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("Failed to open --rpc-file: {}", Options.RpcFilePath));
    }
    std::string Line;
    while (std::getline(Input, Line)) {
        const std::string_view Command = core::TrimAscii(Line);
        if (Command.empty() || Command.front() == '#') {
            continue;
        }
        Commands.emplace_back(Command);
    }
    return Commands;
}

// False for an error and for a result that says "passed": false, on its own or in its golden_diff.
[[nodiscard]] bool SaysSuccess(const core::Json& Response) {
    if (!Response.IsObject() || Response.Contains("error")) {
        return false;
    }
    const core::Json* Judged = Response.Find("result");
    if (Judged == nullptr) {
        return true;
    }
    if (const core::Json* GoldenDiff = Judged->Find("golden_diff"); GoldenDiff != nullptr && GoldenDiff->IsObject()) {
        Judged = GoldenDiff;
    }
    const core::Json* Passed = Judged->Find("passed");
    return Passed == nullptr || Passed->AsBool().value_or(true);
}

[[nodiscard]] bool CheckRpcResponseSucceeded(const std::string& ResponseText) {
    if (ResponseText.empty()) {
        return true;
    }
    const core::Result<core::Json> Response = core::Json::Parse(ResponseText);
    if (!Response) {
        return false;
    }
    return Response->IsArray() ? std::ranges::all_of(Response->Elements(), SaysSuccess) : SaysSuccess(*Response);
}

[[nodiscard]] ExitCode RunMovieWrite(runtime::Runtime& EngineRuntime, const launch::LaunchOptions& Options) {
    const core::Result<MovieWriteSummary> Movie = WriteMovie(
        EngineRuntime,
        MovieWriteOptions{
            .Directory = Options.MovieDirectory,
            .Frames = launch::GetMovieFrames(Options, EngineRuntime.GetConfig()),
            .WarmupFrames = Options.WarmupFrames,
        }
    );
    if (!Movie) {
        PLANA_LOG_ERROR("{}", Movie.error().Message);
        return ExitCode::RuntimeFailed;
    }
    PLANA_LOG_INFO(
        "Wrote {} frames and {} audio frames to '{}' (MP4: python scripts/capture/encode_movie.py {})",
        Movie->FramesWritten,
        Movie->AudioFramesWritten,
        Options.MovieDirectory,
        Options.MovieDirectory
    );
    return ExitCode::Ok;
}

// Stops at the first command that fails, after printing its response.
[[nodiscard]] ExitCode RunRpcCommands(
    agent::EditorCommandRegistry& Commands,
    std::span<const std::string> RpcCommands
) {
    agent::AgentDispatcher Dispatcher(Commands, "rpc");
    for (const std::string& Command : RpcCommands) {
        const std::string Response = Dispatcher.ExecuteRequestText(Command);
        if (!Response.empty()) {
            std::cout << Response << '\n';
        }
        if (!CheckRpcResponseSucceeded(Response)) {
            return ExitCode::RpcFailed;
        }
    }
    return ExitCode::Ok;
}

[[nodiscard]] ExitCode ServeMcpOverStdio(agent::EditorCommandRegistry& Commands) {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    agent::AgentDispatcher Dispatcher(Commands, "mcp_stdio");
    agent::McpServerBridge Bridge(Dispatcher);
    Bridge.RunStreamLoop(std::cin, std::cout);
    return ExitCode::Ok;
}

[[nodiscard]] ExitCode RunRequestedWork(
    agent::EditorCommandRegistry& Commands,
    const launch::LaunchOptions& Options,
    std::span<const std::string> RpcCommands
) {
    if (const ExitCode RpcExit = RunRpcCommands(Commands, RpcCommands); RpcExit != ExitCode::Ok) {
        return RpcExit;
    }
    if (Options.RunMcpStdio) {
        return ServeMcpOverStdio(Commands);
    }
    if (!Options.MovieDirectory.empty()) {
        return RunMovieWrite(Commands.GetRuntime(), Options);
    }
    const bool HasWindow = Options.Mode == runtime::RuntimeMode::Window;
    const bool PlaysWithOthers = Options.HostPort.has_value() || !Options.JoinAddress.empty();
    const bool RunsUntilQuit = (HasWindow || PlaysWithOthers) && RpcCommands.empty();
    if (Options.GetFrames() > 0 || RunsUntilQuit) {
        if (!Commands.GetRuntime().Run()) {
            Commands.KeepUnsavedEditsForNextRun();
            return ExitCode::RuntimeFailed;
        }
    }
    return ExitCode::Ok;
}

[[nodiscard]] core::Result<render::ImageDiffResult> CompareWithGolden(
    const render::ImageRgba8& Captured,
    const launch::LaunchOptions& Options
) {
    const core::Result<render::ImageRgba8> Golden = render::LoadPng(Options.GoldenPath);
    if (!Golden) {
        return core::Fail(Golden.error());
    }
    const bool WantsHeatmap = !Options.GoldenDiffPath.empty();
    render::ImageRgba8 Heatmap{};
    const render::ImageDiffResult Diff = render::CompareGoldenImage(
        Captured,
        *Golden,
        render::GoldenDiffThresholds{},
        WantsHeatmap ? &Heatmap : nullptr
    );
    if (WantsHeatmap && Heatmap.IsValid()) {
        if (const core::Result<void> Saved = render::SavePng(Options.GoldenDiffPath, Heatmap); !Saved) {
            PLANA_LOG_WARN("Golden diff image: {}", Saved.error().Message);
        }
    }
    return Diff;
}

// --capture and --golden. Adds the comparison to InspectJson as golden_diff.
[[nodiscard]] ExitCode CaptureAndCompare(
    runtime::Runtime& EngineRuntime,
    const launch::LaunchOptions& Options,
    core::Json& InspectJson
) {
    if (Options.CapturePath.empty() && Options.GoldenPath.empty()) {
        return ExitCode::Ok;
    }
    render::ImageRgba8 Captured{};
    if (const core::Result<void> Rendered = EngineRuntime.RenderAndCaptureOffscreen(Captured); !Rendered) {
        PLANA_LOG_ERROR("The last frame was not captured: {}", Rendered.error().Message);
        return ExitCode::RuntimeFailed;
    }

    ExitCode Exit = ExitCode::Ok;
    if (!Options.CapturePath.empty()) {
        const std::string Metadata = core::ToCanonicalJsonText(EngineRuntime.BuildCaptureMetadata());
        if (const core::Result<void> Saved = render::SavePng(Options.CapturePath, Captured, Metadata); !Saved) {
            PLANA_LOG_ERROR("{}", Saved.error().Message);
            Exit = ExitCode::RuntimeFailed;
        }
    }
    if (Options.GoldenPath.empty()) {
        return Exit;
    }
    const core::Result<render::ImageDiffResult> Diff = CompareWithGolden(Captured, Options);
    if (!Diff) {
        PLANA_LOG_ERROR("Golden image: {}", Diff.error().Message);
        return ExitCode::GoldenMismatch;
    }
    InspectJson["golden_diff"] = Diff->ToJson();
    if (!Diff->Passed) {
        PLANA_LOG_ERROR("Golden Image Diff FAILED (RMSE={:.5f}, SSIM={:.5f})", Diff->Rmse, Diff->Ssim);
        return ExitCode::GoldenMismatch;
    }
    return Exit;
}

// Unless --no-validation, any Vulkan validation error or warning.
[[nodiscard]] bool HasValidationMessages(runtime::Runtime& EngineRuntime, const launch::LaunchOptions& Options) {
    if (!EngineRuntime.IsGraphicsActive() || !Options.EnableValidation) {
        return false;
    }
    const rhi::ValidationStats Messages = EngineRuntime.TryGetRenderer()->GetDevice().GetValidationStats();
    if (Messages.ErrorCount == 0 && Messages.WarningCount == 0) {
        return false;
    }
    PLANA_LOG_ERROR(
        "Vulkan Validation Layers reported {} errors, {} warnings",
        Messages.ErrorCount,
        Messages.WarningCount
    );
    return true;
}

[[nodiscard]] ExitCode RunAndReport(
    agent::EditorCommandRegistry& Commands,
    const launch::LaunchOptions& Options,
    std::span<const std::string> RpcCommands,
    const agent::AgentIpcServer* AgentServer
) {
    runtime::Runtime& EngineRuntime = Commands.GetRuntime();
    ExitCode Exit = RunRequestedWork(Commands, Options, RpcCommands);

    core::Json InspectJson = core::Json::MakeObject();
    if (Options.PrintInspectJson) {
        InspectJson = EngineRuntime.Inspect();
        InspectJson["performance"] = EngineRuntime.CapturePerformanceSnapshot();
        if (AgentServer != nullptr) {
            InspectJson["agent_ipc"] = AgentServer->Inspect();
        }
    }
    if (const ExitCode CaptureExit = CaptureAndCompare(EngineRuntime, Options, InspectJson);
        CaptureExit != ExitCode::Ok) {
        Exit = CaptureExit;
    }
    if (HasValidationMessages(EngineRuntime, Options) && Exit == ExitCode::Ok) {
        Exit = ExitCode::ValidationMessages;
    }
    if (Options.PrintInspectJson) {
        std::cout << core::ToCanonicalJsonText(InspectJson) << '\n';
    }
    return Exit;
}

#if defined(PLANA_BUILD_EDITOR)
[[nodiscard]] editor::EditorConfig MakeEditorConfig(
    const runtime::Runtime& EngineRuntime,
    const launch::LaunchOptions& Options,
    bool HasRpcCommands,
    runtime::GameLibrary* Library,
    u16 AgentPort
) {
    editor::EditorConfig Config{};
    Config.ConnectAiChatAtStart = true;
    Config.StartPaused = true;
    Config.KeepUnsavedEdits = true;
    // A run with an end of its own (--frames, --rpc) reports the crash and stops.
    Config.RelaunchAfterCrash = Options.GetFrames() == 0 && !HasRpcCommands;
    Config.CrashedProcess = Options.CrashedProcess;
    Config.GameLibrary = Library;
    Config.AiChatStateDirectory = Options.AiChatDirectory;
    Config.PreferencesFile = editor::GetDefaultPreferencesFile();
    Config.OsLanguages = EngineRuntime.GetPlatform().GetPreferredLanguages();
    Config.AgentPort = AgentPort;
    return Config;
}
#endif

[[nodiscard]] ExitCode RunStartedEngine(
    runtime::Runtime& EngineRuntime,
    const launch::LaunchOptions& Options,
    std::span<const std::string> RpcCommands,
    [[maybe_unused]] runtime::GameLibrary* Library,
    [[maybe_unused]] bool StoppedRestartedProcess
) {
    agent::EditorCommandRegistry Commands(EngineRuntime);
    if (Options.CheckContent) {
        return static_cast<ExitCode>(launch::ReportContentCheck(Commands.CheckContent()));
    }
    // Before the Editor, whose rebuild-and-restart keeps this port so a relay holding it finds the engine again.
    std::unique_ptr<agent::AgentIpcServer> AgentServer;
    if (Options.AgentPort.has_value()) {
        AgentServer = std::make_unique<agent::AgentIpcServer>(Commands, "agent_port");
        if (const core::Result<void> Started = AgentServer->Start({.Port = *Options.AgentPort}); !Started) {
            PLANA_LOG_ERROR("The agent server did not start: {}", Started.error().Message);
            return ExitCode::RuntimeFailed;
        }
    }

#if defined(PLANA_BUILD_EDITOR)
    std::unique_ptr<editor::EditorSession> Editor;
    if (Options.LaunchEditor) {
        const u16 AgentPort = AgentServer != nullptr ? AgentServer->GetBoundPort() : u16{0};
        Editor = std::make_unique<editor::EditorSession>();
        editor::EditorConfig Config =
            MakeEditorConfig(EngineRuntime, Options, !RpcCommands.empty(), Library, AgentPort);
        Config.StoppedRestartedProcess = StoppedRestartedProcess;
        if (!Editor->Initialize(Commands, Config)) {
            return ExitCode::RuntimeFailed;
        }
    }
#endif

    u64 ScreenshotHookId = 0;
    if (Options.Mode == runtime::RuntimeMode::Window && EngineRuntime.IsGraphicsActive()) {
        ScreenshotHookId = EngineRuntime.RegisterFrameBoundaryHook([&] {
            [[maybe_unused]] const std::optional<core::Result<std::string>> Outcome =
                SaveScreenshotOnKeyPress(EngineRuntime);
#if defined(PLANA_BUILD_EDITOR)
            if (Outcome.has_value() && Editor != nullptr) {
                Editor->ShowOutcome(*Outcome);
            }
#endif
        });
    }

    const ExitCode Exit = RunAndReport(Commands, Options, RpcCommands, AgentServer.get());

    AgentServer.reset();
    EngineRuntime.UnregisterFrameBoundaryHook(ScreenshotHookId);
#if defined(PLANA_BUILD_EDITOR)
    if (Editor != nullptr) {
        Editor->Shutdown();
    }
#endif
    return Exit;
}

[[nodiscard]] ExitCode RunEngine(
    const launch::LaunchOptions& Options,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project,
    runtime::GameLibrary* Library
) {
    if (const core::Result<void> Available = CheckModeIsInThisBuild(Options); !Available) {
        PLANA_LOG_ERROR("{}", Available.error().Message);
        return ExitCode::BadArguments;
    }
    const core::Result<std::vector<std::string>> RpcCommands = ReadRpcCommands(Options);
    if (!RpcCommands) {
        PLANA_LOG_ERROR("{}", RpcCommands.error().Message);
        return ExitCode::BadArguments;
    }
    if (Options.CrashedProcess.has_value() &&
        !platform::WaitForProcessExit(*Options.CrashedProcess, std::chrono::seconds(30))) {
        PLANA_LOG_WARN("The crashed process {} has not ended; its agent port may be taken", *Options.CrashedProcess);
    }

    if (Options.LaunchEditor) {
        platform::SetCrashNotice("The Editor stopped because of an error.");
    }

    bool StoppedRestartedProcess = false;
    if (Options.RestartedProcess.has_value() &&
        !platform::WaitForProcessExit(*Options.RestartedProcess, std::chrono::seconds(60))) {
        StoppedRestartedProcess = platform::StopProcess(*Options.RestartedProcess);
        if (!StoppedRestartedProcess) {
            PLANA_LOG_WARN(
                "The restarted process {} has not ended; its agent port may be taken",
                *Options.RestartedProcess
            );
        }
    }

    runtime::Runtime EngineRuntime;
    if (!launch::StartRuntime(EngineRuntime, Options, GameModule, Project)) {
        return ExitCode::RuntimeFailed;
    }
#if defined(PLANA_BUILD_EDITOR)
    if (Options.ReplacedProcess.has_value()) {
        editor::TakeOver(*Options.ReplacedProcess);
    }
#endif
    const ExitCode Exit = RunStartedEngine(EngineRuntime, Options, *RpcCommands, Library, StoppedRestartedProcess);
    EngineRuntime.Shutdown();
    return Exit;
}

[[nodiscard]] ExitCode CookShaders(const launch::LaunchOptions& Options) {
    platform::VirtualFileSystem Files;
    Files.Initialize(
        platform::VfsConfig{
            .CustomContentRoot = Options.ContentRootDirectory,
            .GameContentRoot = Options.GameContentRootDirectory,
        }
    );
    const core::Result<u32> Cooked = render::CookShaders(Options.ShaderCookDirectory, Files);
    if (!Cooked) {
        PLANA_LOG_ERROR("--cook-shaders: {}", Cooked.error().Message);
        return ExitCode::RuntimeFailed;
    }
    return ExitCode::Ok;
}

}  // namespace

i32 RunCli(
    std::span<const std::string_view> Args,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project,
    runtime::GameLibrary* Library
) {
    const core::Result<launch::LaunchOptions> Options = launch::ParseArgs(Args, launch::LaunchBuild::Development);
    if (!Options) {
        PLANA_LOG_ERROR("{}", Options.error().Message);
        std::cerr << launch::GetUsageText(launch::LaunchBuild::Development);
        return static_cast<i32>(ExitCode::BadArguments);
    }
    if (Options->ShowHelp) {
        std::cout << launch::GetUsageText(launch::LaunchBuild::Development);
        return static_cast<i32>(ExitCode::Ok);
    }
    launch::ApplyLogLevels(*Options);
    const ExitCode Exit = Options->ShaderCookDirectory.empty() ? RunEngine(*Options, GameModule, Project, Library)
                                                               : CookShaders(*Options);
    return static_cast<i32>(Exit);
}

i32 RunMain(
    i32 Argc,
    char** Argv,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project,
    runtime::GameLibrary* Library
) {
#if defined(PLANA_HEADLESS_ONLY)
    constexpr bool BareRunOpensWindow = false;
#else
    constexpr bool BareRunOpensWindow = true;
#endif
    const std::vector<std::string> Args = launch::ComposeArgs(Argc, Argv, Project.DefaultScene, BareRunOpensWindow);
    const std::vector<std::string_view> ArgViews(Args.begin(), Args.end());
    return RunCli(ArgViews, GameModule, Project, Library);
}

}  // namespace plana::cli
