#include "plana/cli/CliApp.h"

#include <cstdio>
#include <format>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ScreenshotKey.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentIpcServer.h"
#include "plana/agent/McpServerBridge.h"
#include "plana/cli/MovieWriter.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Result.h"
#include "plana/launch/Launch.h"
#include "plana/platform/Process.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/ShaderCooking.h"
#include "plana/rhi/Device.h"
#if !defined(PLANA_HEADLESS_ONLY)
#include "plana/devtools/DevToolsApp.h"
#endif
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

namespace plana::cli {

namespace {

bool LoadScriptLines(const std::string& ScriptPath, std::vector<std::string>& OutLines) {
    std::ifstream Input(ScriptPath);
    if (!Input.is_open()) {
        return false;
    }
    std::string Line;
    while (std::getline(Input, Line)) {
        while (!Line.empty() && (Line.back() == '\r' || Line.back() == '\n' || Line.back() == ' ')) {
            Line.pop_back();
        }
        usize Start = 0;
        while (Start < Line.size() && (Line[Start] == ' ' || Line[Start] == '\t')) {
            ++Start;
        }
        if (Start >= Line.size() || Line[Start] == '#') {
            continue;
        }
        OutLines.push_back(Line.substr(Start));
    }
    return true;
}

bool CheckRpcResponseSucceeded(const std::string& RawResponse) {
    if (RawResponse.empty()) {
        return true;
    }
    std::optional<core::Json> ParsedResponse = core::Json::Parse(RawResponse);
    if (!ParsedResponse.has_value()) {
        return false;
    }
    const core::Json& Response = *ParsedResponse;
    const auto CheckSingle = [](const core::Json& Item) -> bool {
        if (!Item.IsObject()) {
            return false;
        }
        if (Item.Contains("error")) {
            return false;
        }
        if (Item.Contains("result") && Item["result"].IsObject() && Item["result"].Contains("golden_diff") &&
            Item["result"]["golden_diff"].IsObject()) {
            return Item["result"]["golden_diff"]["passed"].AsBool().value_or(true);
        }
        return Item.Contains("result") ? Item["result"]["passed"].AsBool().value_or(true) : true;
    };

    if (Response.IsArray()) {
        for (const core::Json& Entry : Response.Elements()) {
            if (!CheckSingle(Entry)) {
                return false;
            }
        }
        return true;
    }
    return CheckSingle(Response);
}

i32 RunMovieWrite(runtime::Runtime& EngineRuntime, const launch::LaunchOptions& Options) {
    const core::Result<MovieWriteSummary> Movie = WriteMovie(
        EngineRuntime,
        MovieWriteOptions{
            .Directory = Options.MovieDirectory,
            .Frames = launch::GetMovieFrames(Options, EngineRuntime.GetConfig()),
            .WarmupFrames = Options.WarmupFrames,
        }
    );
    if (!Movie) {
        PLANA_LOG_ERROR(Cli, "{}", Movie.error().Message);
        return 1;
    }
    PLANA_LOG_INFO(
        Cli,
        "Wrote {} frames and {} audio frames to '{}' (MP4: python scripts/encode_movie.py {})",
        Movie->FramesWritten,
        Movie->AudioFramesWritten,
        Options.MovieDirectory,
        Options.MovieDirectory
    );
    return 0;
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
i32 RunCli(
    std::span<const std::string_view> Args,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project
) {
    const core::Result<launch::LaunchOptions> Parsed = launch::ParseArgs(Args, launch::LaunchBuild::Development);
    if (!Parsed) {
        PLANA_LOG_ERROR(Cli, "{}", Parsed.error().Message);
        std::cerr << launch::GetUsageText(launch::LaunchBuild::Development);
        return 2;
    }
    if (Parsed->ShowHelp) {
        std::cout << launch::GetUsageText(launch::LaunchBuild::Development);
        return 0;
    }
    launch::ApplyLogLevels(*Parsed);
    if (!Parsed->ShaderCookDirectory.empty()) {
        const core::Result<u32> Cooked = render::CookShaders(Parsed->ShaderCookDirectory);
        if (!Cooked) {
            PLANA_LOG_ERROR(Cli, "--cook-shaders: {}", Cooked.error().Message);
            return 1;
        }
        return 0;
    }

#if defined(PLANA_HEADLESS_ONLY)
    if (Parsed->Mode == runtime::RuntimeMode::Window) {
        PLANA_LOG_ERROR(Cli, "--window and --devtools are unavailable when built with PLANA_HEADLESS_ONLY=ON");
        return 2;
    }
#endif

    std::vector<std::string> BatchCommands = Parsed->InlineRpcCommands;
    if (!Parsed->RpcFilePath.empty()) {
        if (!LoadScriptLines(Parsed->RpcFilePath, BatchCommands)) {
            std::cerr << "Failed to open --rpc-file: " << Parsed->RpcFilePath << '\n';
            return 2;
        }
    }

    const bool StructuredStdout = Parsed->PrintInspectJson || Parsed->RunMcpStdio || !BatchCommands.empty();
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    if (StructuredStdout) {
        core::Logger::SetConsoleEnabled(false);
    }

    runtime::Runtime EngineRuntime;
    if (!launch::StartRuntime(EngineRuntime, *Parsed, GameModule, Project)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        return 1;
    }

    std::shared_ptr<agent::RebuildRestartSwitch> RebuildRestart;
#if !defined(PLANA_HEADLESS_ONLY)
    std::unique_ptr<devtools::DevToolsSession> ActiveDevTools;
    if (Parsed->LaunchDevTools) {
        ActiveDevTools = std::make_unique<devtools::DevToolsSession>();
        devtools::DevToolsConfig ToolsConfig{};
        ToolsConfig.ConnectAiChatAtStart = true;
        ToolsConfig.StartPaused = true;
        if (!ActiveDevTools->Initialize(EngineRuntime, ToolsConfig)) {
            EngineRuntime.Shutdown();
            core::Logger::SetConsoleEnabled(PreviousConsole);
            return 1;
        }
        RebuildRestart = ActiveDevTools->GetRebuildRestartSwitch();
    }
#endif

    u64 ScreenshotHookId = 0;
    if (Parsed->Mode == runtime::RuntimeMode::Window && EngineRuntime.IsGraphicsActive()) {
        ScreenshotHookId = EngineRuntime.RegisterFrameBoundaryHook([&EngineRuntime] {
            SaveScreenshotOnKeyPress(EngineRuntime);
        });
    }

    i32 ExitCode = 0;

    std::unique_ptr<agent::AgentIpcServer> IpcServer;
    if (Parsed->AgentPort.has_value()) {
        IpcServer = std::make_unique<agent::AgentIpcServer>(EngineRuntime);
        if (const core::Result<void> Started =
                IpcServer->Start(agent::AgentIpcServerConfig{.Port = *Parsed->AgentPort});
            !Started) {
            PLANA_LOG_ERROR(Cli, "The agent server did not start: {}", Started.error().Message);
#if !defined(PLANA_HEADLESS_ONLY)
            if (ActiveDevTools != nullptr) {
                ActiveDevTools->Shutdown();
                ActiveDevTools.reset();
            }
#endif
            EngineRuntime.Shutdown();
            core::Logger::SetConsoleEnabled(PreviousConsole);
            return 1;
        }
        IpcServer->GetDispatcher().SetRebuildRestartSwitch(RebuildRestart);
    }

    if (!BatchCommands.empty()) {
        agent::AgentDispatcher Dispatcher(EngineRuntime);
        Dispatcher.SetRebuildRestartSwitch(RebuildRestart);
        for (const std::string& Command : BatchCommands) {
            const std::string Response = Dispatcher.ExecuteRequestText(Command);
            if (!Response.empty()) {
                std::cout << Response << '\n';
            }
            if (!CheckRpcResponseSucceeded(Response)) {
                ExitCode = 5;
                break;
            }
        }
    }

    if (ExitCode == 0) {
        if (Parsed->RunMcpStdio) {
#if defined(_WIN32)
            (void)_setmode(_fileno(stdin), _O_BINARY);
            (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
            agent::AgentDispatcher Dispatcher(EngineRuntime);
            Dispatcher.SetRebuildRestartSwitch(RebuildRestart);
            agent::McpServerBridge Bridge(Dispatcher);
            ExitCode = Bridge.RunStreamLoop(std::cin, std::cout);
        } else if (!Parsed->MovieDirectory.empty()) {
            ExitCode = RunMovieWrite(EngineRuntime, *Parsed);
        } else if (Parsed->GetFrames() > 0 || (Parsed->Mode == runtime::RuntimeMode::Window && BatchCommands.empty())) {
            EngineRuntime.Run();
        }
    }

    core::Json InspectJson;
    if (Parsed->PrintInspectJson) {
        InspectJson = EngineRuntime.Inspect();
        InspectJson["performance"] = EngineRuntime.CapturePerformanceSnapshot();
        if (IpcServer != nullptr) {
            InspectJson["agent_ipc"] = IpcServer->Inspect();
        }
    }

    const bool NeedCapture = !Parsed->CapturePath.empty() || !Parsed->GoldenPath.empty();
    if (NeedCapture) {
        render::ImageRgba8 Captured{};
        if (!EngineRuntime.RenderAndCaptureOffscreen(Captured)) {
            PLANA_LOG_ERROR(Cli, "Failed to capture offscreen frame");
            ExitCode = 1;
        } else {
            if (!Parsed->CapturePath.empty()) {
                const core::Result<void> Saved = render::SavePng(
                    Parsed->CapturePath,
                    Captured,
                    core::ToCanonicalJsonText(EngineRuntime.BuildCaptureMetadata())
                );
                if (!Saved) {
                    PLANA_LOG_ERROR(Cli, "{}", Saved.error().Message);
                    ExitCode = 1;
                }
            }

            if (!Parsed->GoldenPath.empty()) {
                const core::Result<render::ImageRgba8> LoadedGolden = render::LoadPng(Parsed->GoldenPath);
                if (!LoadedGolden) {
                    PLANA_LOG_ERROR(Cli, "Golden image: {}", LoadedGolden.error().Message);
                    ExitCode = 3;
                } else {
                    const render::ImageRgba8& Expected = *LoadedGolden;
                    render::ImageRgba8 DiffHeatmap{};
                    const render::ImageDiffResult Diff = render::CompareGoldenImage(
                        Captured,
                        Expected,
                        render::GoldenDiffThresholds{},
                        Parsed->GoldenDiffPath.empty() ? nullptr : &DiffHeatmap
                    );
                    if (!Parsed->GoldenDiffPath.empty() && DiffHeatmap.IsValid()) {
                        if (const core::Result<void> Saved = render::SavePng(Parsed->GoldenDiffPath, DiffHeatmap);
                            !Saved) {
                            PLANA_LOG_WARN(Cli, "Golden diff image: {}", Saved.error().Message);
                        }
                    }
                    if (Parsed->PrintInspectJson) {
                        InspectJson["golden_diff"] = Diff.ToJson();
                    }
                    if (!Diff.Passed) {
                        PLANA_LOG_ERROR(
                            Cli,
                            "Golden Image Diff FAILED (RMSE={:.5f}, SSIM={:.5f})",
                            Diff.Rmse,
                            Diff.Ssim
                        );
                        ExitCode = 3;
                    }
                }
            }
        }
    }

    if (EngineRuntime.IsGraphicsActive() && Parsed->EnableValidation) {
        const rhi::ValidationStats Value = EngineRuntime.GetRenderer()->GetDevice().GetValidationStats();
        if (Value.ErrorCount > 0 || Value.WarningCount > 0) {
            PLANA_LOG_ERROR(
                Cli,
                "Vulkan Validation Layers reported {} errors, {} warnings",
                Value.ErrorCount,
                Value.WarningCount
            );
            if (ExitCode == 0) {
                ExitCode = 4;
            }
        }
    }

    if (Parsed->PrintInspectJson) {
        if (InspectJson.IsEmpty()) {
            InspectJson = EngineRuntime.Inspect();
            InspectJson["performance"] = EngineRuntime.CapturePerformanceSnapshot();
        }
        std::cout << core::ToCanonicalJsonText(InspectJson) << '\n';
    }

    if (IpcServer != nullptr) {
        IpcServer->Stop();
        IpcServer.reset();
    }
    EngineRuntime.UnregisterFrameBoundaryHook(ScreenshotHookId);
    std::optional<platform::ProcessLaunchRequest> Handoff;
#if !defined(PLANA_HEADLESS_ONLY)
    if (ActiveDevTools != nullptr) {
        Handoff = ActiveDevTools->TakePendingHandoff();
        ActiveDevTools->Shutdown();
        ActiveDevTools.reset();
    }
#endif
    EngineRuntime.Shutdown();
    if (Handoff.has_value()) {
        if (const core::Result<void> Launched = platform::LaunchDetachedProcess(*Handoff); !Launched) {
            PLANA_LOG_ERROR(Cli, "Scene handoff failed: {}", Launched.error().Message);
            ExitCode = 1;
        }
    }
    core::Logger::SetConsoleEnabled(PreviousConsole);
    return ExitCode;
}

i32 RunMain(i32 Argc, char** Argv, gameplay::IGameModule* GameModule, const runtime::GameProjectConfig& Project) {
#if defined(PLANA_HEADLESS_ONLY)
    constexpr bool BareRunOpensWindow = false;
#else
    constexpr bool BareRunOpensWindow = true;
#endif
    const std::vector<std::string> Args = launch::ComposeArgs(Argc, Argv, Project.DefaultScene, BareRunOpensWindow);
    const std::vector<std::string_view> ArgViews(Args.begin(), Args.end());
    return RunCli(ArgViews, GameModule, Project);
}

}  // namespace plana::cli
