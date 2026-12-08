#include "plana/cli/CliApp.h"

#include <charconv>
#include <cstdio>
#include <exception>
#include <format>
#include <fstream>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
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
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/gameplay/GameModule.h"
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

template <typename IntType>
bool ParseUnsigned(std::string_view Text, IntType& OutValue) {
    if (Text.empty()) {
        return false;
    }
    i32 Base = 10;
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
    const nlohmann::json Response = nlohmann::json::parse(RawResponse, nullptr, false);
    if (Response.is_discarded()) {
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

    if (Response.is_array()) {
        for (const auto& Entry : Response) {
            if (!CheckSingle(Entry)) {
                return false;
            }
        }
        return true;
    }
    return CheckSingle(Response);
}

// --write-movie: steps the frames itself instead of Runtime::Run.
i32 RunMovieWrite(runtime::Runtime& EngineRuntime, const CliOptions& Options) {
    const MovieWriteResult Movie = WriteMovie(
        EngineRuntime,
        MovieWriteOptions{
            .Directory = Options.MovieDirectory,
            .Frames = Options.Frames,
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

// Parses one --log-level value: "<level>" or "<Category>=<level>" (Category = a LogCategory name such as Physics).
bool ParseLogLevelOverride(std::string_view Value, LogLevelOverride& OutOverride, std::string& OutError) {
    const usize Equals = Value.find('=');
    const std::string_view LevelName = Equals == std::string_view::npos ? Value : Value.substr(Equals + 1);
    OutOverride.Category.reset();
    if (Equals != std::string_view::npos) {
        const std::string_view CategoryName = Value.substr(0, Equals);
        OutOverride.Category = core::EnumFromName<core::LogCategory>(CategoryName);
        if (!OutOverride.Category.has_value()) {
            std::string Names;
            for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
                Names += Names.empty() ? "" : ", ";
                Names += core::Logger::CategoryToString(Category);
            }
            OutError = std::format("Unknown log category '{}' in --log-level ({})", CategoryName, Names);
            return false;
        }
    }
    if (!core::TryParseLogLevel(LevelName, OutOverride.Level)) {
        OutError = std::format("Unknown log level '{}' in --log-level (debug, info, warn, error, fatal)", LevelName);
        return false;
    }
    return true;
}

}  // namespace

std::string GetUsageText() {
    return "Usage: plana [options]\n"
           "\n"
           "With no options at all (e.g. double-clicking plana.exe) an empty scene opens in a\n"
           "maximized window; same as: --window --maximized --scene empty\n"
           "\n"
           "Execution & Rendering Options:\n"
           "  --headless                 Run in headless mode (default)\n"
           "  --window                   Run with an SDL3 + Vulkan 1.3 window\n"
           "  --devtools                 Launch Dear ImGui DevTools (docked viewport layout;\n"
           "                             starts on an empty scene unless --scene is given)\n"
           "  --render                   Enable Vulkan 1.3 offscreen rendering in headless mode\n"
           "  --no-render                Disable GPU rendering subsystem\n"
           "  --no-validation            Disable Vulkan Validation Layers\n"
           "  --scene <NAME|PATH>        'empty' (default), 'sandbox', or .scene.json\n"
           "  --content-root <DIR>       Override VFS logical content root directory\n"
           "  --game-content-root <DIR>  Directory behind 'game://' (default: the game project's content)\n"
           "  --capture-dir <DIR>        Directory behind the writable 'captures' VFS mount\n"
           "                             (agent render.capture output; default <repo>/scratch/captures)\n"
           "  --no-hot-reload            Do not watch scene/Tuning files (benchmarks)\n"
           "  --hot-reload-poll-ms <MS>  Minimum interval between Hot Reload polls\n"
           "                             (default: every frame headless, 100 window)\n"
           "  --instance <ID>            Instance tag for multi-instance logging & inspection\n"
           "  --log-level <[CATEGORY=]LEVEL>\n"
           "                             Lowest log level kept: 'debug' for every category or\n"
           "                             'Physics=debug' for one (repeatable; default info)\n"
           "  --capture <PNG>            Save final rendered frame to PNG (implies --render)\n"
           "  --golden <PNG>             Compare rendered frame against Golden PNG (SSIM/RMSE)\n"
           "  --diff-out <PNG>           Save visual diff heatmap PNG when --golden is used\n"
           "  --write-movie <DIR>        Offline movie: step the deterministic clock, save every frame as\n"
           "                             <DIR>/frame_NNNNNN.png + audio.wav + movie.json (implies --render;\n"
           "                             --frames default 900 = 15 s; --warmup-frames are not saved).\n"
           "                             MP4: python scripts/encode_movie.py <DIR>\n"
           "  --frames <N>               Execute N frames and exit (default: 1 headless, 0 "
           "window)\n"
           "  --warmup-frames <N>        Run N extra leading frames excluded from timing stats\n"
           "                             (--frames N stays the measured count)\n"
           "  --seed <U64>              Deterministic simulation seed (decimal or 0x hex)\n"
           "  --threads <N>              Worker thread count for JobSystem (0 = auto)\n"
           "  --width <PX>               Viewport/offscreen width (default: 1280)\n"
           "  --height <PX>              Viewport/offscreen height (default: 720)\n"
           "  --maximized                Open window maximized (default for --devtools)\n"
           "\n"
           "Agent Control Plane (JSON-RPC IPC & MCP):\n"
           "  --agent-port <PORT>        Start loopback JSON-RPC IPC server on 127.0.0.1:<PORT> "
           "(0=auto)\n"
           "  --connect-port <PORT>      Attach CLI/MCP client to running instance on <PORT>\n"
           "  --agent-token <TOKEN>      Token for --connect-port (default: PLANA_AGENT_TOKEN or the\n"
           "                             token file for that port, written when its IPC server starts)\n"
           "  --rpc <JSON>               Execute inline JSON-RPC command (repeatable)\n"
           "  --script <FILE.jsonl>      Execute newline-delimited JSON-RPC scenario script\n"
           "  --mcp                      Run Model Context Protocol (MCP) server over stdio\n"
           "  --inspect                  Print Runtime::Inspect() JSON to stdout upon exit\n"
           "  -h, --help                 Show this help message\n";
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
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
        } else if (Arg == "--devtools") {
            Result.Options.LaunchDevTools = true;
            if (Result.Options.Graphics == runtime::GraphicsMode::Auto) {
                Result.Options.Graphics = runtime::GraphicsMode::Enabled;
            }
        } else if (Arg == "--render") {
            Result.Options.Graphics = runtime::GraphicsMode::Enabled;
        } else if (Arg == "--no-render") {
            Result.Options.Graphics = runtime::GraphicsMode::Disabled;
        } else if (Arg == "--no-validation") {
            Result.Options.EnableValidation = false;
        } else if (Arg == "--no-hot-reload") {
            Result.Options.EnableHotReload = false;
        } else if (Arg == "--hot-reload-poll-ms") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            u32 IntervalMs = 0;
            if (!ParseUnsigned(Value, IntervalMs)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid integer for --hot-reload-poll-ms: '{}'", Value);
                return Result;
            }
            Result.Options.HotReloadPollIntervalMs = IntervalMs;
        } else if (Arg == "--log-level") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            LogLevelOverride LevelOverride;
            if (!ParseLogLevelOverride(Value, LevelOverride, Result.ErrorMessage)) {
                Result.Ok = false;
                return Result;
            }
            Result.Options.LogLevels.push_back(LevelOverride);
        } else if (Arg == "--instance") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.InstanceName = std::string(Value);
        } else if (Arg == "--agent-token") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.AgentToken = std::string(Value);
        } else if (Arg == "--capture-dir") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.CaptureDirectory = std::string(Value);
        } else if (Arg == "--content-root") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.ContentRootDirectory = std::string(Value);
        } else if (Arg == "--game-content-root") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.GameContentRootDirectory = std::string(Value);
        } else if (Arg == "--scene") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (Value == "empty") {
                Result.Options.SceneFilePath.clear();
            } else if (Value == "sandbox") {
                Result.Options.SceneFilePath = "engine://scenes/default_sandbox.scene.json";
            } else if (Value.ends_with(".json")) {
                Result.Options.SceneFilePath = std::string(Value);
            } else {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid --scene value: '{}'", Value);
                return Result;
            }
        } else if (Arg == "--capture") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.CapturePath = std::string(Value);
            if (Result.Options.Graphics == runtime::GraphicsMode::Auto) {
                Result.Options.Graphics = runtime::GraphicsMode::Enabled;
            }
        } else if (Arg == "--golden") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.GoldenPath = std::string(Value);
            if (Result.Options.Graphics == runtime::GraphicsMode::Auto) {
                Result.Options.Graphics = runtime::GraphicsMode::Enabled;
            }
        } else if (Arg == "--write-movie") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.MovieDirectory = std::string(Value);
            if (Result.Options.Graphics == runtime::GraphicsMode::Auto) {
                Result.Options.Graphics = runtime::GraphicsMode::Enabled;
            }
        } else if (Arg == "--diff-out") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.DiffOutputPath = std::string(Value);
        } else if (Arg == "--agent-port") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Value, Result.Options.AgentPort)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid port for --agent-port: '{}'", Value);
                return Result;
            }
            Result.Options.EnableAgentIpc = true;
        } else if (Arg == "--connect-port") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Value, Result.Options.ConnectPort) || Result.Options.ConnectPort == 0) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid port for --connect-port: '{}'", Value);
                return Result;
            }
        } else if (Arg == "--rpc") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.InlineRpcCommands.emplace_back(Value);
        } else if (Arg == "--script") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            Result.Options.RpcScriptPath = std::string(Value);
        } else if (Arg == "--mcp") {
            Result.Options.RunMcpStdio = true;
        } else if (Arg == "--inspect") {
            Result.Options.PrintInspectJson = true;
        } else if (Arg == "--frames") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Value, Result.Options.Frames)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid integer for --frames: '{}'", Value);
                return Result;
            }
            Result.Options.FramesExplicit = true;
        } else if (Arg == "--warmup-frames") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Value, Result.Options.WarmupFrames)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid integer for --warmup-frames: '{}'", Value);
                return Result;
            }
        } else if (Arg == "--seed") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Value, Result.Options.Seed)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid integer for --seed: '{}'", Value);
                return Result;
            }
        } else if (Arg == "--threads") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Value, Result.Options.WorkerThreads)) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid integer for --threads: '{}'", Value);
                return Result;
            }
        } else if (Arg == "--width") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Value, Result.Options.Width) || Result.Options.Width == 0) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid width: '{}'", Value);
                return Result;
            }
            Result.Options.WindowSizeExplicit = true;
        } else if (Arg == "--height") {
            const auto Value = RequireValue(Arg);
            if (!Result.Ok) {
                return Result;
            }
            if (!ParseUnsigned(Value, Result.Options.Height) || Result.Options.Height == 0) {
                Result.Ok = false;
                Result.ErrorMessage = std::format("Invalid height: '{}'", Value);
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

    if (Result.Options.LaunchDevTools) {
        if (!Result.Options.ModeExplicit && !Result.Options.FramesExplicit) {
            Result.Options.Mode = runtime::RuntimeMode::Window;
        }
        if (Result.Options.Mode == runtime::RuntimeMode::Window && !Result.Options.WindowSizeExplicit) {
            Result.Options.Maximized = true;
        }
    }

    if (!Result.Options.MovieDirectory.empty()) {
        if (Result.Options.Mode != runtime::RuntimeMode::Headless || Result.Options.LaunchDevTools ||
            Result.Options.RunMcpStdio || Result.Options.Graphics == runtime::GraphicsMode::Disabled) {
            Result.Ok = false;
            Result.ErrorMessage =
                "--write-movie runs headless with rendering; drop --window, --devtools, --mcp and "
                "--no-render";
            return Result;
        }
        if (!Result.Options.FramesExplicit) {
            Result.Options.Frames = DefaultMovieFrames;
            Result.Options.FramesExplicit = true;
        }
        if (Result.Options.Frames == 0u) {
            Result.Ok = false;
            Result.ErrorMessage = "--write-movie needs --frames of at least 1";
            return Result;
        }
    }

    if (!Result.Options.FramesExplicit) {
        const bool HasRpcBatch = !Result.Options.InlineRpcCommands.empty() || !Result.Options.RpcScriptPath.empty();
        if (Result.Options.RunMcpStdio || HasRpcBatch) {
            Result.Options.Frames = 0u;
        } else {
            Result.Options.Frames = (Result.Options.Mode == runtime::RuntimeMode::Headless) ? 1u : 0u;
        }
    }

    if (Result.Options.Frames > std::numeric_limits<u64>::max() - Result.Options.WarmupFrames) {
        Result.Ok = false;
        Result.ErrorMessage = "--frames plus --warmup-frames overflows the frame counter";
        return Result;
    }

    return Result;
}

std::vector<std::string> BuildEngineCliArgs(std::span<const std::string_view> Args, bool BareRunOpensWindow) {
    if (Args.empty() && BareRunOpensWindow) {
        return {"--window", "--maximized", "--scene", "empty"};
    }
    return {Args.begin(), Args.end()};
}

std::vector<std::string> BuildGameCliArgs(
    std::span<const std::string_view> Args,
    std::string_view DefaultScene,
    bool BareRunOpensWindow
) {
    std::vector<std::string> Out;
    Out.reserve(Args.size() + 3u);
    bool HasSceneArg = false;
    bool WantsHelp = false;
    for (const std::string_view Arg : Args) {
        Out.emplace_back(Arg);
        if (Arg == "--scene") {
            HasSceneArg = true;
        } else if (Arg == "-h" || Arg == "--help") {
            WantsHelp = true;
        }
    }
    if (Args.empty() && BareRunOpensWindow) {
        Out.emplace_back("--window");
    }
    if (!HasSceneArg && !WantsHelp && !DefaultScene.empty()) {
        Out.emplace_back("--scene");
        Out.emplace_back(DefaultScene);
    }
    return Out;
}

i32 RunGameCli(i32 Argc, char** Argv, gameplay::IGameModule& GameModule, std::string_view DefaultScene) {
    try {
        std::vector<std::string_view> RawArgs;
        for (i32 Index = 1; Index < Argc; ++Index) {
            RawArgs.emplace_back(Argv[Index]);
        }
#if defined(PLANA_HEADLESS_ONLY)
        constexpr bool BareRunOpensWindow = false;
#else
        constexpr bool BareRunOpensWindow = true;
#endif
        const std::vector<std::string> OwnedArgs = BuildGameCliArgs(RawArgs, DefaultScene, BareRunOpensWindow);
        std::vector<std::string_view> ViewArgs(OwnedArgs.begin(), OwnedArgs.end());
        return RunCli(ViewArgs, &GameModule);
    } catch (const std::exception& Ex) {
        const std::string ModuleName(GameModule.GetName());
        std::fprintf(stderr, "[FATAL][%s] Unhandled exception: %s\n", ModuleName.c_str(), Ex.what());
        return 1;
    } catch (...) {
        const std::string ModuleName(GameModule.GetName());
        std::fprintf(stderr, "[FATAL][%s] Unhandled unknown exception\n", ModuleName.c_str());
        return 1;
    }
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
i32 RunCli(std::span<const std::string_view> Args, gameplay::IGameModule* GameModule) {
    const ParseResult Parsed = ParseArgs(Args);
    if (!Parsed.Ok) {
        PLANA_LOG_ERROR(Cli, "{}", Parsed.ErrorMessage);
        std::cerr << GetUsageText();
        return 2;
    }

    if (Parsed.Options.ShowHelp) {
        std::cout << GetUsageText();
        return 0;
    }
    for (const LogLevelOverride& LevelOverride : Parsed.Options.LogLevels) {
        if (LevelOverride.Category.has_value()) {
            core::Logger::SetMinLevel(*LevelOverride.Category, LevelOverride.Level);
        } else {
            core::Logger::SetMinLevel(LevelOverride.Level);
        }
    }

#if defined(PLANA_HEADLESS_ONLY)
    if (Parsed.Options.LaunchDevTools) {
        PLANA_LOG_ERROR(Cli, "--devtools is unavailable when built with PLANA_HEADLESS_ONLY=ON");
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
        Client.SetAuthToken(Parsed.Options.AgentToken);
        if (!Client.Connect(Parsed.Options.ConnectPort)) {
            std::cerr << "Failed to connect to PlanaEngine IPC server on 127.0.0.1:" << Parsed.Options.ConnectPort
                      << ": " << Client.GetLastError() << '\n';
            return 1;
        }

        const bool PreviousConsole = core::Logger::IsConsoleEnabled();
        core::Logger::SetConsoleEnabled(false);

        if (Parsed.Options.RunMcpStdio) {
#if defined(_WIN32)
            (void)_setmode(_fileno(stdin), _O_BINARY);
            (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
            agent::McpServerBridge Bridge(Client);
            const i32 Rc = Bridge.RunStreamLoop(std::cin, std::cout);
            core::Logger::SetConsoleEnabled(PreviousConsole);
            return Rc;
        }

        i32 RemoteExit = 0;
        for (const std::string& Command : BatchCommands) {
            std::string Response;
            std::string Error;
            if (!Client.SendRawRequest(Command, Response, Error)) {
                std::cerr << "IPC error: " << Error << '\n';
                core::Logger::SetConsoleEnabled(PreviousConsole);
                return 5;
            }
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
    const bool StructuredStdout =
        Parsed.Options.PrintInspectJson || Parsed.Options.RunMcpStdio || !BatchCommands.empty();
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    if (StructuredStdout) {
        core::Logger::SetConsoleEnabled(false);
    }

    runtime::RuntimeConfig Config{};
    Config.InstanceName = Parsed.Options.InstanceName;
    Config.Mode = Parsed.Options.Mode;
    Config.Graphics = Parsed.Options.Graphics;
    Config.EnableGpuValidation = Parsed.Options.EnableValidation;
    Config.ContentRootDirectory = Parsed.Options.ContentRootDirectory;
    Config.GameContentRootDirectory = Parsed.Options.GameContentRootDirectory;
    Config.InitialScenePath = Parsed.Options.SceneFilePath;
    Config.CaptureDirectory = Parsed.Options.CaptureDirectory;
    Config.EnableHotReload = Parsed.Options.EnableHotReload;
    Config.HotReloadPollIntervalMs = Parsed.Options.HotReloadPollIntervalMs;
    Config.EnableAgentIpc = Parsed.Options.EnableAgentIpc;
    Config.AgentIpcPort = Parsed.Options.AgentPort;
    Config.Window.Width = Parsed.Options.Width;
    Config.Window.Height = Parsed.Options.Height;
    Config.Window.Maximized = Parsed.Options.Maximized;
    Config.RandomSeed = Parsed.Options.Seed;
    Config.WorkerThreads = Parsed.Options.WorkerThreads;
    // --frames is the measured frame count; warm-up frames run first and are excluded from timing stats.
    // MaxFrames == 0 means "run until quit", so warm-up only extends a bounded run.
    Config.MaxFrames = (Parsed.Options.Frames > 0) ? Parsed.Options.Frames + Parsed.Options.WarmupFrames : 0u;
    Config.TimingWarmupFrames = Parsed.Options.WarmupFrames;
    Config.GameModule = GameModule;
    Config.EnableFrameReadback = !Parsed.Options.MovieDirectory.empty();

    runtime::Runtime EngineRuntime;
    if (!EngineRuntime.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_LOG_ERROR(Cli, "Failed to initialize PlanaEngine Runtime");
        return 1;
    }

    if (Parsed.Options.SceneFilePath.empty()) {
        EngineRuntime.ClearWorldScene("empty");
    }

#if !defined(PLANA_HEADLESS_ONLY)
    std::unique_ptr<devtools::DevToolsSession> ActiveDevTools;
    if (Parsed.Options.LaunchDevTools) {
        ActiveDevTools = std::make_unique<devtools::DevToolsSession>();
        devtools::DevToolsConfig ToolsConfig{};
        // A person is at the window: the AI chat connects right away. Headless runs (captures, scripts) do not start
        // an agent.
        ToolsConfig.ConnectAiChatAtStart = Parsed.Options.Mode == runtime::RuntimeMode::Window;
        if (!ActiveDevTools->Initialize(EngineRuntime, ToolsConfig)) {
            EngineRuntime.Shutdown();
            core::Logger::SetConsoleEnabled(PreviousConsole);
            return 1;
        }
    }
#endif

    // PrtScr in a window saves a screenshot with capture metadata and copies it to the clipboard.
    u64 ScreenshotHookId = 0;
    if (Parsed.Options.Mode == runtime::RuntimeMode::Window && EngineRuntime.IsGraphicsActive()) {
        ScreenshotHookId = EngineRuntime.RegisterFrameBoundaryHook([&EngineRuntime] {
            SaveScreenshotOnKeyPress(EngineRuntime);
        });
    }

    i32 ExitCode = 0;

    // Optional local loopback IPC server.
    std::unique_ptr<agent::AgentIpcServer> IpcServer;
    if (Parsed.Options.EnableAgentIpc) {
        IpcServer = std::make_unique<agent::AgentIpcServer>(EngineRuntime);
        if (!IpcServer->Start(agent::AgentIpcServerConfig{.Port = Parsed.Options.AgentPort})) {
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
    }

    // Execute inline/script JSON-RPC commands deterministically before/around frame loop.
    if (!BatchCommands.empty()) {
        agent::AgentDispatcher Dispatcher(EngineRuntime);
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
        if (Parsed.Options.RunMcpStdio) {
#if defined(_WIN32)
            (void)_setmode(_fileno(stdin), _O_BINARY);
            (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
            agent::AgentDispatcher Dispatcher(EngineRuntime);
            agent::McpServerBridge Bridge(Dispatcher);
            ExitCode = Bridge.RunStreamLoop(std::cin, std::cout);
        } else if (!Parsed.Options.MovieDirectory.empty()) {
            ExitCode = RunMovieWrite(EngineRuntime, Parsed.Options);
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
            PLANA_LOG_ERROR(Cli, "Failed to capture offscreen frame");
            ExitCode = 1;
        } else {
            if (!Parsed.Options.CapturePath.empty() &&
                !render::SavePng(
                    Parsed.Options.CapturePath,
                    Captured,
                    core::ToCanonicalJsonText(EngineRuntime.BuildCaptureMetadata())
                )) {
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

    if (EngineRuntime.IsGraphicsActive() && Parsed.Options.EnableValidation) {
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
        std::string HandoffError;
        if (!platform::LaunchDetachedProcess(*Handoff, HandoffError)) {
            PLANA_LOG_ERROR(Cli, "Scene handoff failed: {}", HandoffError);
            ExitCode = 1;
        }
    }
    core::Logger::SetConsoleEnabled(PreviousConsole);
    return ExitCode;
}

}  // namespace plana::cli
