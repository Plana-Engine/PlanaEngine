#include "plana/cli/CliApp.h"

#include <charconv>
#include <cstdio>
#include <format>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>

#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentIpcClient.h"
#include "plana/agent/AgentIpcServer.h"
#include "plana/agent/McpServerBridge.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/rhi/Device.h"
#if !defined(PLANA_HEADLESS_ONLY)
#include "plana/inspector/InspectorApp.h"
#endif
#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

namespace plana::cli {

namespace {

template <typename IntType>
bool ParseUnsigned(std::string_view Text, IntType& OutValue) {
    if (Text.empty()) {
        return false;
    }
    int Base = 10;
    if (Text.size() > 2 && Text[0] == '0' && (Text[1] == 'x' || Text[1] == 'X')) {
        Text.remove_prefix(2);
        Base = 16;
    }
    IntType Value = 0;
    const auto* Begin = Text.data();
    const auto* End = Text.data() + Text.size();
    const auto [Ptr, ErrorCode] = std::from_chars(Begin, End, Value, Base);
    if (ErrorCode != std::errc{} || Ptr != End) {
        return false;
    }
    OutValue = Value;
    return true;
}

bool ParseDouble(std::string_view Text, f64& OutValue) {
    if (Text.empty()) {
        return false;
    }
    f64 Value = 0.0;
    const auto* Begin = Text.data();
    const auto* End = Text.data() + Text.size();
    const auto [Ptr, ErrorCode] = std::from_chars(Begin, End, Value);
    if (ErrorCode != std::errc{} || Ptr != End) {
        return false;
    }
    OutValue = Value;
    return true;
}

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
    const nlohmann::json Resp = nlohmann::json::parse(RawResponse, nullptr, false);
    if (Resp.is_discarded()) {
        return false;
    }
    const auto CheckSingle = [](const nlohmann::json& Item) -> bool {
        if (!Item.is_object()) {
            return false;
        }
        if (Item.contains("error")) {
            return false;
        }
        if (Item.contains("result") && Item["result"].is_object() && Item["result"].contains("golden_diff") &&
            Item["result"]["golden_diff"].is_object()) {
            return Item["result"]["golden_diff"].value("passed", true);
        }
        return true;
    };

    if (Resp.is_array()) {
        for (const auto& Entry : Resp) {
            if (!CheckSingle(Entry)) {
                return false;
            }
        }
        return true;
    }
    return CheckSingle(Resp);
}

}  // namespace

std::string GetUsageText() {
    return "Usage: plana [options]\n"
           "\n"
           "Execution & Rendering Options:\n"
           "  --headless                 Run in headless mode (default)\n"
           "  --window                   Run with an SDL3 + Vulkan 1.3 window\n"
           "  --inspector                   Launch docked Dear ImGui Inspector overlay\n"
           "  --render                   Enable Vulkan 1.3 offscreen rendering in headless mode\n"
           "  --no-render                Disable GPU rendering subsystem\n"
           "  --no-validation            Disable Vulkan Validation Layers\n"
           "  --scene <NAME|PATH>        'cube' (default), 'triangle', 'empty', 'sandbox', or "
           ".scene.json\n"
           "  --content-root <DIR>       Override VFS logical content root directory\n"
           "  --tuning <PATH>            Load declarative Tuning JSON file (Hot Reload supported)\n"
           "  --instance <ID>            Instance tag for multi-instance logging & inspection\n"
           "  --capture <PNG>            Save final rendered frame to PNG (implies --render)\n"
           "  --golden <PNG>             Compare rendered frame against Golden PNG (SSIM/RMSE)\n"
           "  --diff-out <PNG>           Save visual diff heatmap PNG when --golden is used\n"
           "  --frames <N>               Execute N frames and exit (default: 1 headless, 0 "
           "window)\n"
           "  --seed <U64>               Deterministic simulation seed (decimal or 0x hex)\n"
           "  --threads <N>              Worker thread count for JobSystem (0 = auto)\n"
           "  --hz <HZ>                  Fixed simulation tick frequency (default: 60)\n"
           "  --width <PX>               Viewport/offscreen width (default: 1280)\n"
           "  --height <PX>              Viewport/offscreen height (default: 720)\n"
           "  --maximized                Open window maximized (default for --inspector)\n"
           "\n"
           "Agent Control Plane (JSON-RPC IPC & MCP):\n"
           "  --agent-port <PORT>        Start loopback JSON-RPC IPC server on 127.0.0.1:<PORT> "
           "(0=auto)\n"
           "  --agent-serve              Block and serve IPC requests until agent.shutdown\n"
           "  --connect-port <PORT>      Attach CLI/MCP client to running instance on <PORT>\n"
           "  --rpc <JSON>               Execute inline JSON-RPC command (repeatable)\n"
           "  --script <FILE.jsonl>      Execute newline-delimited JSON-RPC scenario script\n"
           "  --mcp                      Run Model Context Protocol (MCP) server over stdio\n"
           "  --inspect                  Print Runtime::Inspect() JSON to stdout upon exit\n"
           "  -h, --help                 Show this help message\n";
}

ParseResult ParseArgs(std::span<const std::string_view> Args) {
    ParseResult Result{};

    for (usize Index = 0; Index < Args.size(); ++Index) {
        const std::string_view Arg = Args[Index];

        auto RequireValue = [&](std::string_view FlagName) -> std::string_view {
            if (Index + 1 >= Args.size()) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Missing value for '{}'", FlagName);
                return {};
            }
            return Args[++Index];
        };

        if (Arg == "-h" || Arg == "--help") {
            Result.Options.ShowHelp = true;
            return Result;
        } else if (Arg == "--headless") {
            Result.Options.Mode = runtime::RuntimeMode::Headless;
            Result.Options.ModeExplicit = true;
        } else if (Arg == "--window") {
            Result.Options.Mode = runtime::RuntimeMode::Window;
            Result.Options.ModeExplicit = true;
        } else if (Arg == "--inspector") {
            Result.Options.LaunchInspector = true;
            if (Result.Options.Graphics == runtime::GraphicsMode::Auto) {
                Result.Options.Graphics = runtime::GraphicsMode::Enabled;
            }
        } else if (Arg == "--render") {
            Result.Options.Graphics = runtime::GraphicsMode::Enabled;
        } else if (Arg == "--no-render") {
            Result.Options.Graphics = runtime::GraphicsMode::Disabled;
        } else if (Arg == "--no-validation") {
            Result.Options.EnableValidation = false;
        } else if (Arg == "--instance") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.InstanceName = std::string(Val);
        } else if (Arg == "--content-root") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.ContentRootDir = std::string(Val);
        } else if (Arg == "--tuning") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.TuningConfigPath = std::string(Val);
        } else if (Arg == "--scene") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.SceneExplicit = true;
            if (Val == "cube" || Val == "rotating_cube") {
                Result.Options.DemoScene = render::DemoSceneKind::RotatingCube;
                Result.Options.StartEmptyWorldScene = false;
                Result.Options.SceneFilePath.clear();
            } else if (Val == "triangle" || Val == "tri") {
                Result.Options.DemoScene = render::DemoSceneKind::Triangle;
                Result.Options.StartEmptyWorldScene = false;
                Result.Options.SceneFilePath.clear();
            } else if (Val == "empty") {
                Result.Options.DemoScene = render::DemoSceneKind::WorldScene;
                Result.Options.StartEmptyWorldScene = true;
                Result.Options.SceneFilePath.clear();
            } else if (Val == "sandbox") {
                Result.Options.DemoScene = render::DemoSceneKind::WorldScene;
                Result.Options.StartEmptyWorldScene = false;
                Result.Options.SceneFilePath = "scenes/default_sandbox.scene.json";
            } else if (Val.ends_with(".json")) {
                Result.Options.DemoScene = render::DemoSceneKind::WorldScene;
                Result.Options.StartEmptyWorldScene = false;
                Result.Options.SceneFilePath = std::string(Val);
            } else {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid --scene value: '{}'", Val);
                return Result;
            }
        } else if (Arg == "--capture") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.CapturePath = std::string(Val);
            if (Result.Options.Graphics == runtime::GraphicsMode::Auto) {
                Result.Options.Graphics = runtime::GraphicsMode::Enabled;
            }
        } else if (Arg == "--golden") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.GoldenPath = std::string(Val);
            if (Result.Options.Graphics == runtime::GraphicsMode::Auto) {
                Result.Options.Graphics = runtime::GraphicsMode::Enabled;
            }
        } else if (Arg == "--diff-out") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.DiffOutputPath = std::string(Val);
        } else if (Arg == "--agent-port") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.AgentPort)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid port for --agent-port: '{}'", Val);
                return Result;
            }
            Result.Options.EnableAgentIpc = true;
        } else if (Arg == "--agent-serve") {
            Result.Options.EnableAgentIpc = true;
            Result.Options.AgentServeBlocking = true;
        } else if (Arg == "--connect-port") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.ConnectPort) || Result.Options.ConnectPort == 0) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid port for --connect-port: '{}'", Val);
                return Result;
            }
        } else if (Arg == "--rpc") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.InlineRpcCommands.emplace_back(Val);
        } else if (Arg == "--script") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.RpcScriptPath = std::string(Val);
        } else if (Arg == "--mcp") {
            Result.Options.RunMcpStdio = true;
        } else if (Arg == "--inspect" || Arg == "--json") {
            Result.Options.PrintInspectJson = true;
        } else if (Arg == "--frames") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.Frames)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid integer for --frames: '{}'", Val);
                return Result;
            }
            Result.Options.FramesExplicit = true;
        } else if (Arg == "--seed") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.Seed)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid integer for --seed: '{}'", Val);
                return Result;
            }
        } else if (Arg == "--threads") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.WorkerThreads)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid integer for --threads: '{}'", Val);
                return Result;
            }
        } else if (Arg == "--hz") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseDouble(Val, Result.Options.TickHz) || Result.Options.TickHz <= 0.0) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid positive number for --hz: '{}'", Val);
                return Result;
            }
        } else if (Arg == "--width") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.Width) || Result.Options.Width == 0) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid width: '{}'", Val);
                return Result;
            }
            Result.Options.WindowSizeExplicit = true;
        } else if (Arg == "--height") {
            const auto Val = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Val, Result.Options.Height) || Result.Options.Height == 0) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid height: '{}'", Val);
                return Result;
            }
            Result.Options.WindowSizeExplicit = true;
        } else if (Arg == "--maximized") {
            Result.Options.Maximized = true;
        } else {
            Result.Ok = false;
            Result.ErrorMessage = std::format("Unknown option: '{}'", Arg);
            return Result;
        }
    }

    if (Result.Options.LaunchInspector) {
        if (!Result.Options.ModeExplicit && !Result.Options.FramesExplicit) {
            Result.Options.Mode = runtime::RuntimeMode::Window;
        }
        if (Result.Options.Mode == runtime::RuntimeMode::Window && !Result.Options.WindowSizeExplicit) {
            Result.Options.Maximized = true;
        }
        if (!Result.Options.SceneExplicit) {
            Result.Options.DemoScene = render::DemoSceneKind::WorldScene;
            Result.Options.StartEmptyWorldScene = false;
            Result.Options.SceneFilePath = "scenes/default_sandbox.scene.json";
        }
    }

    if (!Result.Options.FramesExplicit) {
        const bool HasRpcBatch = !Result.Options.InlineRpcCommands.empty() || !Result.Options.RpcScriptPath.empty();
        if (Result.Options.RunMcpStdio || Result.Options.AgentServeBlocking || HasRpcBatch) {
            Result.Options.Frames = 0u;
        } else {
            Result.Options.Frames = (Result.Options.Mode == runtime::RuntimeMode::Headless) ? 1u : 0u;
        }
    }

    return Result;
}

int RunCli(std::span<const std::string_view> Args, gameplay::IGameModule* GameModule) {
    const ParseResult Parsed = ParseArgs(Args);
    if (!Parsed.Ok) {
        PLANA_LOG_ERROR("CLI", "{}", Parsed.ErrorMessage);
        std::cerr << GetUsageText();
        return 2;
    }

    if (Parsed.Options.ShowHelp) {
        std::cout << GetUsageText();
        return 0;
    }

#if defined(PLANA_HEADLESS_ONLY)
    if (Parsed.Options.LaunchInspector) {
        PLANA_LOG_ERROR("CLI", "--inspector is unavailable when built with PLANA_HEADLESS_ONLY=ON");
        return 2;
    }
#endif

    std::vector<std::string> BatchCommands = Parsed.Options.InlineRpcCommands;
    if (!Parsed.Options.RpcScriptPath.empty()) {
        if (!LoadScriptLines(Parsed.Options.RpcScriptPath, BatchCommands)) {
            std::cerr << "Failed to open RPC script file: " << Parsed.Options.RpcScriptPath << '\n';
            return 2;
        }
    }

    // 1. Remote attach mode (--connect-port <PORT>): bridge MCP or execute RPCs without booting a
    // local Runtime.
    if (Parsed.Options.ConnectPort != 0) {
        agent::AgentIpcClient Client;
        if (!Client.Connect(Parsed.Options.ConnectPort)) {
            std::cerr << "Failed to connect to PlanaEngine IPC server on 127.0.0.1:" << Parsed.Options.ConnectPort
                      << '\n';
            return 1;
        }

        const bool PrevConsole = core::Logger::IsConsoleEnabled();
        core::Logger::SetConsoleEnabled(false);

        if (Parsed.Options.RunMcpStdio) {
#if defined(_WIN32)
            (void)_setmode(_fileno(stdin), _O_BINARY);
            (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
            agent::McpServerBridge Bridge(Client);
            const int Rc = Bridge.RunStreamLoop(std::cin, std::cout);
            core::Logger::SetConsoleEnabled(PrevConsole);
            return Rc;
        }

        int RemoteExit = 0;
        for (const std::string& Cmd : BatchCommands) {
            std::string Resp;
            std::string Err;
            if (!Client.SendRawRequest(Cmd, Resp, Err)) {
                std::cerr << "IPC error: " << Err << '\n';
                core::Logger::SetConsoleEnabled(PrevConsole);
                return 5;
            }
            if (!Resp.empty()) {
                std::cout << Resp << '\n';
            }
            if (!CheckRpcResponseSucceeded(Resp)) {
                RemoteExit = 5;
            }
        }
        core::Logger::SetConsoleEnabled(PrevConsole);
        return RemoteExit;
    }

    // 2. Local Runtime mode: silence stdout logging when structured JSON/MCP owns stdout.
    const bool StructuredStdout =
        Parsed.Options.PrintInspectJson || Parsed.Options.RunMcpStdio || !BatchCommands.empty();
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    if (StructuredStdout) {
        core::Logger::SetConsoleEnabled(false);
    }

    runtime::RuntimeConfig Config{};
    Config.InstanceName = Parsed.Options.InstanceName;
    Config.Mode = Parsed.Options.Mode;
    Config.Graphics = Parsed.Options.Graphics;
    Config.EnableGpuValidation = Parsed.Options.EnableValidation;
    Config.DemoScene = Parsed.Options.DemoScene;
    Config.ContentRootDir = Parsed.Options.ContentRootDir;
    Config.InitialScenePath = Parsed.Options.SceneFilePath;
    Config.TuningConfigPath = Parsed.Options.TuningConfigPath;
    Config.EnableAgentIpc = Parsed.Options.EnableAgentIpc;
    Config.AgentIpcPort = Parsed.Options.AgentPort;
    Config.Window.Width = Parsed.Options.Width;
    Config.Window.Height = Parsed.Options.Height;
    Config.Window.Maximized = Parsed.Options.Maximized;
    Config.FixedTimestepSeconds = 1.0 / Parsed.Options.TickHz;
    Config.RandomSeed = Parsed.Options.Seed;
    Config.WorkerThreads = Parsed.Options.WorkerThreads;
    Config.MaxFrames = Parsed.Options.Frames;
    Config.GameModule = GameModule;

    runtime::Runtime EngineRuntime;
    if (!EngineRuntime.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PrevConsole);
        PLANA_LOG_ERROR("CLI", "Failed to initialize PlanaEngine Runtime");
        return 1;
    }

    if (Parsed.Options.StartEmptyWorldScene) {
        EngineRuntime.ClearWorldScene("empty");
    }

#if !defined(PLANA_HEADLESS_ONLY)
    std::unique_ptr<inspector::InspectorSession> ActiveInspector;
    if (Parsed.Options.LaunchInspector) {
        ActiveInspector = std::make_unique<inspector::InspectorSession>();
        if (!ActiveInspector->Initialize(EngineRuntime)) {
            EngineRuntime.Shutdown();
            core::Logger::SetConsoleEnabled(PrevConsole);
            return 1;
        }
    }
#endif

    int ExitCode = 0;

    // Optional local loopback IPC server.
    std::unique_ptr<agent::AgentIpcServer> IpcServer;
    if (Parsed.Options.EnableAgentIpc) {
        IpcServer = std::make_unique<agent::AgentIpcServer>(EngineRuntime);
        if (!IpcServer->Start(agent::AgentIpcServerConfig{.Port = Parsed.Options.AgentPort})) {
#if !defined(PLANA_HEADLESS_ONLY)
            if (ActiveInspector != nullptr) {
                ActiveInspector->Shutdown();
                ActiveInspector.reset();
            }
#endif
            EngineRuntime.Shutdown();
            core::Logger::SetConsoleEnabled(PrevConsole);
            return 1;
        }
    }

    // Execute inline/script JSON-RPC commands deterministically before/around frame loop.
    if (!BatchCommands.empty()) {
        agent::AgentDispatcher Dispatcher(EngineRuntime);
        for (const std::string& Cmd : BatchCommands) {
            const std::string Resp = Dispatcher.ExecuteRequestText(Cmd);
            if (!Resp.empty()) {
                std::cout << Resp << '\n';
            }
            if (!CheckRpcResponseSucceeded(Resp)) {
                ExitCode = 5;
                break;
            }
        }
    }

    if (ExitCode == 0) {
        if (Parsed.Options.RunMcpStdio) {
#if defined(_WIN32)
            (void)_setmode(_fileno(stdin), _O_BINARY);
            (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
            agent::AgentDispatcher Dispatcher(EngineRuntime);
            agent::McpServerBridge Bridge(Dispatcher);
            ExitCode = Bridge.RunStreamLoop(std::cin, std::cout);
        } else if (Parsed.Options.AgentServeBlocking && IpcServer != nullptr) {
            IpcServer->ServeUntilShutdown();
        } else if (
            Parsed.Options.Frames > 0 || (Parsed.Options.Mode == runtime::RuntimeMode::Window && BatchCommands.empty())
        ) {
            EngineRuntime.Run();
        }
    }

    nlohmann::json InspectJson;
    if (Parsed.Options.PrintInspectJson) {
        InspectJson = EngineRuntime.Inspect();
        if (IpcServer != nullptr) {
            InspectJson["agent_ipc"] = IpcServer->Inspect();
        }
    }

    const bool NeedCapture = !Parsed.Options.CapturePath.empty() || !Parsed.Options.GoldenPath.empty();
    if (NeedCapture) {
        render::ImageRgba8 Captured{};
        if (!EngineRuntime.RenderAndCaptureOffscreen(Captured)) {
            PLANA_LOG_ERROR("CLI", "Failed to capture offscreen frame");
            ExitCode = 1;
        } else {
            if (!Parsed.Options.CapturePath.empty() && !render::SavePng(Parsed.Options.CapturePath, Captured)) {
                ExitCode = 1;
            }

            if (!Parsed.Options.GoldenPath.empty()) {
                render::ImageRgba8 Expected{};
                if (!render::LoadPng(Parsed.Options.GoldenPath, Expected)) {
                    ExitCode = 3;
                } else {
                    render::ImageRgba8 DiffHeatmap{};
                    const render::ImageDiffResult Diff = render::CompareGoldenImage(
                        Captured,
                        Expected,
                        render::GoldenDiffThresholds{},
                        Parsed.Options.DiffOutputPath.empty() ? nullptr : &DiffHeatmap
                    );
                    if (!Parsed.Options.DiffOutputPath.empty() && DiffHeatmap.IsValid()) {
                        (void)render::SavePng(Parsed.Options.DiffOutputPath, DiffHeatmap);
                    }
                    if (Parsed.Options.PrintInspectJson) {
                        InspectJson["golden_diff"] = Diff.ToJson();
                    }
                    if (!Diff.Passed) {
                        PLANA_LOG_ERROR(
                            "CLI",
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

    if (EngineRuntime.IsGraphicsActive() && Parsed.Options.EnableValidation) {
        const rhi::ValidationStats Val = EngineRuntime.GetRenderer()->GetDevice().GetValidationStats();
        if (Val.ErrorCount > 0 || Val.WarningCount > 0) {
            PLANA_LOG_ERROR(
                "CLI",
                "Vulkan Validation Layers reported {} errors, {} warnings",
                Val.ErrorCount,
                Val.WarningCount
            );
            if (ExitCode == 0) {
                ExitCode = 4;
            }
        }
    }

    if (Parsed.Options.PrintInspectJson) {
        if (InspectJson.empty()) {
            InspectJson = EngineRuntime.Inspect();
        }
        std::cout << InspectJson.dump(2) << '\n';
    }

    if (IpcServer != nullptr) {
        IpcServer->Stop();
        IpcServer.reset();
    }
#if !defined(PLANA_HEADLESS_ONLY)
    if (ActiveInspector != nullptr) {
        ActiveInspector->Shutdown();
        ActiveInspector.reset();
    }
#endif
    EngineRuntime.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
    return ExitCode;
}

}  // namespace plana::cli
