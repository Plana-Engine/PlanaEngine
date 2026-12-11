#include "plana/cli/CliApp.h"

#include <cstdio>
#include <exception>
#include <format>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ScreenshotKey.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentIpcClient.h"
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
        return true;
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

// --write-movie: steps the frames itself instead of Runtime::Run.
i32 RunMovieWrite(runtime::Runtime& EngineRuntime, const launch::LaunchOptions& Options) {
    const MovieWriteResult Movie = WriteMovie(
        EngineRuntime,
        MovieWriteOptions{
            .Directory = Options.MovieDirectory,
            .Frames = launch::GetMovieFrames(Options, EngineRuntime.GetConfig()),
            .WarmupFrames = Options.WarmupFrames,
        }
    );
    if (!Movie.Ok) {
        PLANA_LOG_ERROR(Cli, "{}", Movie.ErrorMessage);
        return 1;
    }
    PLANA_LOG_INFO(
        Cli,
        "Wrote {} frames and {} audio frames to '{}' (MP4: python scripts/encode_movie.py {})",
        Movie.FramesWritten,
        Movie.AudioFramesWritten,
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

    // 1. Remote attach mode (--connect-port <PORT>, --connect-running): bridge MCP or execute RPCs without booting a
    // local Runtime.
    if (Parsed->ConnectPort != 0 || Parsed->ConnectRunning) {
        agent::AgentIpcClient Client;
        Client.SetAuthToken(Parsed->AgentToken);
        if (Parsed->ConnectRunning) {
            // The MCP bridge starts without an engine and connects on the first tool call, so an agent session opened
            // before the engine still reaches it.
            if (!Parsed->RunMcpStdio && !Client.ConnectToRunningEngine()) {
                std::cerr << Client.GetLastError() << '\n';
                return 1;
            }
        } else if (!Client.Connect(Parsed->ConnectPort)) {
            std::cerr << "Failed to connect to PlanaEngine IPC server on 127.0.0.1:" << Parsed->ConnectPort << ": "
                      << Client.GetLastError() << '\n';
            return 1;
        }

        const bool PreviousConsole = core::Logger::IsConsoleEnabled();
        core::Logger::SetConsoleEnabled(false);

        if (Parsed->RunMcpStdio) {
#if defined(_WIN32)
            (void)_setmode(_fileno(stdin), _O_BINARY);
            (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
            agent::McpServerBridge Bridge(
                Client,
                Parsed->ConnectRunning ? agent::McpReconnect::RunningEngine : agent::McpReconnect::Never
            );
            const i32 Rc = Bridge.RunStreamLoop(std::cin, std::cout);
            core::Logger::SetConsoleEnabled(PreviousConsole);
            return Rc;
        }

        i32 RemoteExit = 0;
        for (const std::string& Command : BatchCommands) {
            const core::Result<std::string> Sent = Client.SendRawRequest(Command);
            if (!Sent) {
                std::cerr << "IPC error: " << Sent.error().Message << '\n';
                core::Logger::SetConsoleEnabled(PreviousConsole);
                return 5;
            }
            const std::string& Response = *Sent;
            if (!Response.empty()) {
                std::cout << Response << '\n';
            }
            if (!CheckRpcResponseSucceeded(Response)) {
                RemoteExit = 5;
            }
        }
        core::Logger::SetConsoleEnabled(PreviousConsole);
        return RemoteExit;
    }

    // 2. Local Runtime mode: silence stdout logging when structured JSON/MCP owns stdout.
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

    // DevTools' AI chat can rebuild and restart this process; every agent dispatcher made here shares its switch, so
    // engine_rebuild_restart works from any connection while DevTools is open (null without DevTools: refused).
    std::shared_ptr<agent::RebuildRestartSwitch> RebuildRestart;
#if !defined(PLANA_HEADLESS_ONLY)
    std::unique_ptr<devtools::DevToolsSession> ActiveDevTools;
    if (Parsed->LaunchDevTools) {
        ActiveDevTools = std::make_unique<devtools::DevToolsSession>();
        devtools::DevToolsConfig ToolsConfig{};
        // DevTools always opens a window, so a person is there: the AI chat connects right away.
        ToolsConfig.ConnectAiChatAtStart = true;
        // Opens like an editor: the scene waits for Play (F5).
        ToolsConfig.StartPaused = true;
        if (!ActiveDevTools->Initialize(EngineRuntime, ToolsConfig)) {
            EngineRuntime.Shutdown();
            core::Logger::SetConsoleEnabled(PreviousConsole);
            return 1;
        }
        RebuildRestart = ActiveDevTools->GetRebuildRestartSwitch();
    }
#endif

    // PrtScr in a window saves a screenshot with capture metadata and copies it to the clipboard.
    u64 ScreenshotHookId = 0;
    if (Parsed->Mode == runtime::RuntimeMode::Window && EngineRuntime.IsGraphicsActive()) {
        ScreenshotHookId = EngineRuntime.RegisterFrameBoundaryHook([&EngineRuntime] {
            SaveScreenshotOnKeyPress(EngineRuntime);
        });
    }

    i32 ExitCode = 0;

    // Optional local loopback IPC server.
    std::unique_ptr<agent::AgentIpcServer> IpcServer;
    if (Parsed->AgentPort.has_value()) {
        IpcServer = std::make_unique<agent::AgentIpcServer>(EngineRuntime);
        if (!IpcServer->Start(agent::AgentIpcServerConfig{.Port = *Parsed->AgentPort})) {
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

    // Execute inline/script JSON-RPC commands deterministically before/around frame loop.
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
            if (!Parsed->CapturePath.empty() &&
                !render::SavePng(
                    Parsed->CapturePath,
                    Captured,
                    core::ToCanonicalJsonText(EngineRuntime.BuildCaptureMetadata())
                )) {
                ExitCode = 1;
            }

            if (!Parsed->GoldenPath.empty()) {
                render::ImageRgba8 Expected{};
                if (!render::LoadPng(Parsed->GoldenPath, Expected)) {
                    ExitCode = 3;
                } else {
                    render::ImageRgba8 DiffHeatmap{};
                    const render::ImageDiffResult Diff = render::CompareGoldenImage(
                        Captured,
                        Expected,
                        render::GoldenDiffThresholds{},
                        Parsed->GoldenDiffPath.empty() ? nullptr : &DiffHeatmap
                    );
                    if (!Parsed->GoldenDiffPath.empty() && DiffHeatmap.IsValid()) {
                        (void)render::SavePng(Parsed->GoldenDiffPath, DiffHeatmap);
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
        }
        std::cout << core::ToCanonicalJsonText(InspectJson) << '\n';
    }

    if (IpcServer != nullptr) {
        IpcServer->Stop();
        IpcServer.reset();
    }
    EngineRuntime.UnregisterFrameBoundaryHook(ScreenshotHookId);
    // DevTools scene handoff: the successor executable starts only after this process released its agent
    // port, window and GPU device.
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
    try {
        const std::vector<std::string> Args = launch::ComposeArgs(Argc, Argv, Project.DefaultScene, BareRunOpensWindow);
        const std::vector<std::string_view> ArgViews(Args.begin(), Args.end());
        return RunCli(ArgViews, GameModule, Project);
    } catch (const std::exception& Ex) {
        std::fprintf(stderr, "[FATAL][Cli] Unhandled exception: %s\n", Ex.what());
        return 1;
    } catch (...) {
        std::fprintf(stderr, "[FATAL][Cli] Unhandled unknown exception\n");
        return 1;
    }
}

}  // namespace plana::cli
