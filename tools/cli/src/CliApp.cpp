#include "plana/cli/CliApp.h"

#include <chrono>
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
#include "plana/agent/EditorCommandRegistry.h"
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
#if defined(PLANA_BUILD_EDITOR)
#include "plana/editor/EditorApp.h"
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
    const core::Result<core::Json> ParsedResponse = core::Json::Parse(RawResponse);
    if (!ParsedResponse) {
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
        PLANA_LOG_ERROR("{}", Movie.error().Message);
        return 1;
    }
    PLANA_LOG_INFO(
        "Wrote {} frames and {} audio frames to '{}' (MP4: python scripts/capture/encode_movie.py {})",
        Movie->FramesWritten,
        Movie->AudioFramesWritten,
        Options.MovieDirectory,
        Options.MovieDirectory
    );
    return 0;
}

// Runs each --rpc command in order; 5 at the first one that fails (its response is still printed), else 0.
i32 RunBatchCommands(agent::EditorCommandRegistry& Commands, const std::vector<std::string>& BatchCommands) {
    agent::AgentDispatcher Dispatcher(Commands, "rpc");
    for (const std::string& Command : BatchCommands) {
        const std::string Response = Dispatcher.ExecuteRequestText(Command);
        if (!Response.empty()) {
            std::cout << Response << '\n';
        }
        if (!CheckRpcResponseSucceeded(Response)) {
            return 5;
        }
    }
    return 0;
}

void CaptureAndCompare(
    runtime::Runtime& EngineRuntime,
    const launch::LaunchOptions& Options,
    core::Json& InspectJson,
    i32& ExitCode
) {
    if (Options.CapturePath.empty() && Options.GoldenPath.empty()) {
        return;
    }
    render::ImageRgba8 Captured{};
    if (!EngineRuntime.RenderAndCaptureOffscreen(Captured)) {
        PLANA_LOG_ERROR("Failed to capture offscreen frame");
        ExitCode = 1;
    } else {
        if (!Options.CapturePath.empty()) {
            const core::Result<void> Saved = render::SavePng(
                Options.CapturePath,
                Captured,
                core::ToCanonicalJsonText(EngineRuntime.BuildCaptureMetadata())
            );
            if (!Saved) {
                PLANA_LOG_ERROR("{}", Saved.error().Message);
                ExitCode = 1;
            }
        }

        if (!Options.GoldenPath.empty()) {
            const core::Result<render::ImageRgba8> LoadedGolden = render::LoadPng(Options.GoldenPath);
            if (!LoadedGolden) {
                PLANA_LOG_ERROR("Golden image: {}", LoadedGolden.error().Message);
                ExitCode = 3;
            } else {
                const render::ImageRgba8& Expected = *LoadedGolden;
                render::ImageRgba8 DiffHeatmap{};
                const render::ImageDiffResult Diff = render::CompareGoldenImage(
                    Captured,
                    Expected,
                    render::GoldenDiffThresholds{},
                    Options.GoldenDiffPath.empty() ? nullptr : &DiffHeatmap
                );
                if (!Options.GoldenDiffPath.empty() && DiffHeatmap.IsValid()) {
                    if (const core::Result<void> Saved = render::SavePng(Options.GoldenDiffPath, DiffHeatmap); !Saved) {
                        PLANA_LOG_WARN("Golden diff image: {}", Saved.error().Message);
                    }
                }
                if (Options.PrintInspectJson) {
                    InspectJson["golden_diff"] = Diff.ToJson();
                }
                if (!Diff.Passed) {
                    PLANA_LOG_ERROR("Golden Image Diff FAILED (RMSE={:.5f}, SSIM={:.5f})", Diff.Rmse, Diff.Ssim);
                    ExitCode = 3;
                }
            }
        }
    }
}

// Unless --no-validation, a Vulkan validation error or warning fails a run that succeeded otherwise.
void CheckValidationMessages(runtime::Runtime& EngineRuntime, const launch::LaunchOptions& Options, i32& ExitCode) {
    if (!EngineRuntime.IsGraphicsActive() || !Options.EnableValidation) {
        return;
    }
    const rhi::ValidationStats Value = EngineRuntime.TryGetRenderer()->GetDevice().GetValidationStats();
    if (Value.ErrorCount > 0 || Value.WarningCount > 0) {
        PLANA_LOG_ERROR(
            "Vulkan Validation Layers reported {} errors, {} warnings",
            Value.ErrorCount,
            Value.WarningCount
        );
        if (ExitCode == 0) {
            ExitCode = 4;
        }
    }
}

}  // namespace

i32 RunCli(
    std::span<const std::string_view> Args,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project,
    [[maybe_unused]] runtime::GameLibrary* Library
) {
    const core::Result<launch::LaunchOptions> Parsed = launch::ParseArgs(Args, launch::LaunchBuild::Development);
    if (!Parsed) {
        PLANA_LOG_ERROR("{}", Parsed.error().Message);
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
            PLANA_LOG_ERROR("--cook-shaders: {}", Cooked.error().Message);
            return 1;
        }
        return 0;
    }

#if defined(PLANA_HEADLESS_ONLY)
    if (Parsed->Mode == runtime::RuntimeMode::Window) {
        PLANA_LOG_ERROR("--window and --editor are unavailable when built with PLANA_HEADLESS_ONLY=ON");
        return 2;
    }
#endif
#if !defined(PLANA_HEADLESS_ONLY) && !defined(PLANA_BUILD_EDITOR)
    // Headless builds already refused --editor above, since it implies --window.
    if (Parsed->LaunchEditor) {
        PLANA_LOG_ERROR("--editor is unavailable when built with PLANA_BUILD_EDITOR=OFF");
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

    if (Parsed->CrashedProcess.has_value() &&
        !platform::WaitForProcessExit(*Parsed->CrashedProcess, std::chrono::seconds(30))) {
        PLANA_LOG_WARN("The crashed process {} has not ended; its agent port may be taken", *Parsed->CrashedProcess);
    }

    runtime::Runtime EngineRuntime;
    if (!launch::StartRuntime(EngineRuntime, *Parsed, GameModule, Project)) {
        return 1;
    }

    agent::EditorCommandRegistry Commands(EngineRuntime);
    if (Parsed->CheckContent) {
        const i32 ExitCode = launch::ReportContentCheck(Commands.CheckContent());
        EngineRuntime.Shutdown();
        return ExitCode;
    }
    // Before the Editor, whose rebuild-and-restart keeps this port so a relay holding it finds the engine again.
    std::unique_ptr<agent::AgentIpcServer> IpcServer;
    if (Parsed->AgentPort.has_value()) {
        IpcServer = std::make_unique<agent::AgentIpcServer>(Commands, "agent_port");
        if (const core::Result<void> Started =
                IpcServer->Start(agent::AgentIpcServerConfig{.Port = *Parsed->AgentPort});
            !Started) {
            PLANA_LOG_ERROR("The agent server did not start: {}", Started.error().Message);
            EngineRuntime.Shutdown();
            return 1;
        }
    }

#if defined(PLANA_BUILD_EDITOR)
    std::unique_ptr<editor::EditorSession> ActiveEditor;
    if (Parsed->LaunchEditor) {
        ActiveEditor = std::make_unique<editor::EditorSession>();
        editor::EditorConfig ToolsConfig{};
        ToolsConfig.ConnectAiChatAtStart = true;
        ToolsConfig.StartPaused = true;
        ToolsConfig.KeepUnsavedEdits = true;
        // A run with an end of its own (--frames, --rpc) reports the crash and stops.
        ToolsConfig.RelaunchAfterCrash = Parsed->GetFrames() == 0 && BatchCommands.empty();
        ToolsConfig.CrashedProcess = Parsed->CrashedProcess;
        ToolsConfig.GameLibrary = Library;
        ToolsConfig.AiChatStateDirectory = Parsed->AiChatDirectory;
        ToolsConfig.PreferencesFile = editor::GetDefaultPreferencesFile();
        ToolsConfig.AgentPort = IpcServer != nullptr ? IpcServer->GetBoundPort() : 0;
        if (!ActiveEditor->Initialize(Commands, ToolsConfig)) {
            if (IpcServer != nullptr) {
                IpcServer->Stop();
            }
            EngineRuntime.Shutdown();
            return 1;
        }
    }
#endif

    u64 ScreenshotHookId = 0;
    if (Parsed->Mode == runtime::RuntimeMode::Window && EngineRuntime.IsGraphicsActive()) {
        ScreenshotHookId = EngineRuntime.RegisterFrameBoundaryHook([&EngineRuntime] {
            SaveScreenshotOnKeyPress(EngineRuntime);
        });
    }

    i32 ExitCode = 0;

    if (!BatchCommands.empty()) {
        ExitCode = RunBatchCommands(Commands, BatchCommands);
    }

    if (ExitCode == 0) {
        if (Parsed->RunMcpStdio) {
#if defined(_WIN32)
            _setmode(_fileno(stdin), _O_BINARY);
            _setmode(_fileno(stdout), _O_BINARY);
#endif
            agent::AgentDispatcher Dispatcher(Commands, "mcp_stdio");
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

    CaptureAndCompare(EngineRuntime, *Parsed, InspectJson, ExitCode);

    CheckValidationMessages(EngineRuntime, *Parsed, ExitCode);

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
#if defined(PLANA_BUILD_EDITOR)
    if (ActiveEditor != nullptr) {
        Handoff = ActiveEditor->TakePendingHandoff();
        ActiveEditor->Shutdown();
        ActiveEditor.reset();
    }
#endif
    EngineRuntime.Shutdown();
    if (Handoff.has_value()) {
        if (const core::Result<void> Launched = platform::LaunchProcess(*Handoff); !Launched) {
            PLANA_LOG_ERROR("Scene handoff failed: {}", Launched.error().Message);
            ExitCode = 1;
        }
    }
    return ExitCode;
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
