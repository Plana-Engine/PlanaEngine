#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/launch/Launch.h"

namespace plana::launch {

namespace {

// Whole number in decimal or 0x hex.
template <typename IntType>
bool ParseWholeNumber(std::string_view Text, IntType& OutValue) {
    i32 Base = 10;
    if (Text.size() > 2 && Text[0] == '0' && (Text[1] == 'x' || Text[1] == 'X')) {
        Text.remove_prefix(2);
        Base = 16;
    }
    if (Text.empty()) {
        return false;
    }
    IntType Value = 0;
    const char* Begin = Text.data();
    const char* End = Begin + Text.size();
    const auto [Ptr, ErrorCode] = std::from_chars(Begin, End, Value, Base);
    if (ErrorCode != std::errc{} || Ptr != End) {
        return false;
    }
    OutValue = Value;
    return true;
}

template <typename IntType>
core::Result<void> ReadNumber(std::string_view Flag, std::string_view Value, IntType& OutValue) {
    if (!ParseWholeNumber(Value, OutValue)) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} needs a whole number, got '{}'", Flag, Value));
    }
    return {};
}

template <typename IntType>
core::Result<void> ReadPositiveNumber(std::string_view Flag, std::string_view Value, IntType& OutValue) {
    if (!ParseWholeNumber(Value, OutValue) || OutValue == 0) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} needs a whole number of at least 1, got '{}'", Flag, Value)
        );
    }
    return {};
}

// "<level>" or "<Category>=<level>" (Category = a LogCategory name such as Physics).
core::Result<void> ReadLogLevel(LaunchOptions& Options, std::string_view Value) {
    LogLevelOverride Override;
    const usize Equals = Value.find('=');
    const std::string_view LevelName = Equals == std::string_view::npos ? Value : Value.substr(Equals + 1);
    if (Equals != std::string_view::npos) {
        const std::string_view CategoryName = Value.substr(0, Equals);
        Override.Category = core::EnumFromName<core::LogCategory>(CategoryName);
        if (!Override.Category.has_value()) {
            std::string Names;
            for (const core::LogCategory Category : core::EnumValues<core::LogCategory>) {
                Names += Names.empty() ? "" : ", ";
                Names += core::Logger::CategoryToString(Category);
            }
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("Unknown log category '{}' in --log-level ({})", CategoryName, Names)
            );
        }
    }
    if (!core::TryParseLogLevel(LevelName, Override.Level)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("Unknown log level '{}' in --log-level (debug, info, warn, error, fatal)", LevelName)
        );
    }
    Options.LogLevels.push_back(Override);
    return {};
}

core::Result<void> ReadScene(LaunchOptions& Options, std::string_view Value) {
    if (!Value.ends_with(".json")) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "--scene needs a scene file (engine://..., game://... or a path ending in .json), got '{}'",
                Value
            )
        );
    }
    Options.SceneFilePath = std::string(Value);
    return {};
}

using enum LaunchFlagGroup;

// The option table: the one definition of every command-line option, in --help order.
constexpr std::array<LaunchFlag, 35> LaunchFlagTable = {
    LaunchFlag{
        .Name = "--window",
        .ValueName = "",
        .Help = "Open a window (default: headless, no window)",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.Mode = runtime::RuntimeMode::Window;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--devtools",
        .ValueName = "",
        .Help = "Open DevTools (viewport, Hierarchy, Inspector, AI chat) in a window; implies --window",
        .Group = WindowAndRendering,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.LaunchDevTools = true;
            Options.Mode = runtime::RuntimeMode::Window;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--render",
        .ValueName = "",
        .Help = "Render headless frames offscreen (a window always renders)",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.Render = true;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--no-validation",
        .ValueName = "",
        .Help = "Turn off the Vulkan validation layers",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.EnableValidation = false;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--maximized",
        .ValueName = "",
        .Help = "Open the window maximized",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.Maximized = true;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--width",
        .ValueName = "<PX>",
        .Help = "Window or offscreen width (default 1280)",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            return ReadPositiveNumber("--width", Value, Options.Width);
        },
    },
    LaunchFlag{
        .Name = "--height",
        .ValueName = "<PX>",
        .Help = "Window or offscreen height (default 720)",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            return ReadPositiveNumber("--height", Value, Options.Height);
        },
    },
    LaunchFlag{
        .Name = "--scene",
        .ValueName = "<SCENE>",
        .Help = "Scene to open: engine://..., game://... or a .scene.json path\n"
                "(default: the game's default scene; plana.exe: an empty world)",
        .Group = SceneAndContent,
        .DevelopmentOnly = false,
        .Apply = ReadScene,
    },
    LaunchFlag{
        .Name = "--content-root",
        .ValueName = "<DIR>",
        .Help = "Folder behind engine:// (default: the content/ found next to the executable)",
        .Group = SceneAndContent,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.ContentRootDirectory = std::string(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--game-content-root",
        .ValueName = "<DIR>",
        .Help = "Folder behind game:// (default: the game project's content/)",
        .Group = SceneAndContent,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.GameContentRootDirectory = std::string(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--capture-dir",
        .ValueName = "<DIR>",
        .Help = "Folder behind the writable captures/ mount (default <repo>/scratch/captures)",
        .Group = SceneAndContent,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.CaptureDirectory = std::string(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--language",
        .ValueName = "<CODE>",
        .Help = "Language the UI shows: its loc/<CODE>.json string tables (default: the project's default language)",
        .Group = SceneAndContent,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.UiLanguage = std::string(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--pseudo-localize",
        .ValueName = "",
        .Help = "Show every UI string 40% longer and between [ ], to find text that would not fit",
        .Group = SceneAndContent,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.UiPseudoLocalized = true;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--no-hot-reload",
        .ValueName = "",
        .Help = "Do not watch scene, Tuning and shader files (benchmarks)",
        .Group = SceneAndContent,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.EnableHotReload = false;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--frames",
        .ValueName = "<N>",
        .Help = "Run N frames and exit; 0 runs until the window closes\n"
                "(default: 1 headless, 0 in a window or with --mcp, --rpc, --rpc-file)",
        .Group = FramesAndDeterminism,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            u64 Frames = 0;
            if (core::Result<void> Read = ReadNumber("--frames", Value, Frames); !Read) {
                return Read;
            }
            Options.Frames = Frames;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--warmup-frames",
        .ValueName = "<N>",
        .Help = "Run N more frames first, left out of the timing stats",
        .Group = FramesAndDeterminism,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            return ReadNumber("--warmup-frames", Value, Options.WarmupFrames);
        },
    },
    LaunchFlag{
        .Name = "--frame-rate",
        .ValueName = "<HZ>",
        .Help = "Headless frames per second on the deterministic clock (default: the tick rate).\n"
                "Another rate draws frames between ticks interpolated; --write-movie plays at it",
        .Group = FramesAndDeterminism,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            return ReadPositiveNumber("--frame-rate", Value, Options.FrameRateHz);
        },
    },
    LaunchFlag{
        .Name = "--tick-rate",
        .ValueName = "<HZ>",
        .Help = "Fixed simulation ticks per second instead of the game's fixed_tick_hz (10..240)",
        .Group = FramesAndDeterminism,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            if (core::Result<void> Read = ReadPositiveNumber("--tick-rate", Value, Options.TickRateHz); !Read) {
                return Read;
            }
            if (Options.TickRateHz < runtime::MinFixedTickHz || Options.TickRateHz > runtime::MaxFixedTickHz) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format(
                        "--tick-rate {} is outside {}..{}",
                        Options.TickRateHz,
                        runtime::MinFixedTickHz,
                        runtime::MaxFixedTickHz
                    )
                );
            }
            return {};
        },
    },
    LaunchFlag{
        .Name = "--seed",
        .ValueName = "<U64>",
        .Help = "Seed of the deterministic simulation (decimal or 0x hex)",
        .Group = FramesAndDeterminism,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            return ReadNumber("--seed", Value, Options.Seed);
        },
    },
    LaunchFlag{
        .Name = "--threads",
        .ValueName = "<N>",
        .Help = "Job system worker threads (0 = one per core)",
        .Group = FramesAndDeterminism,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            return ReadNumber("--threads", Value, Options.WorkerThreads);
        },
    },
    LaunchFlag{
        .Name = "--instance",
        .ValueName = "<NAME>",
        .Help = "Instance name in logs and Inspect() (default plana-0)",
        .Group = FramesAndDeterminism,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.InstanceName = std::string(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--log-level",
        .ValueName = "<[CATEGORY=]LEVEL>",
        .Help = "Lowest log level kept: 'debug' for every category or 'Physics=debug'\n"
                "for one (repeatable; default info)",
        .Group = FramesAndDeterminism,
        .DevelopmentOnly = false,
        .Apply = ReadLogLevel,
    },
    LaunchFlag{
        .Name = "--capture",
        .ValueName = "<PNG>",
        .Help = "Save the last frame as a PNG with capture metadata (renders)",
        .Group = ImageOutput,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.CapturePath = std::string(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--golden",
        .ValueName = "<PNG>",
        .Help = "Compare the last frame with a golden PNG; exit code 3 when it differs (renders)",
        .Group = ImageOutput,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.GoldenPath = std::string(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--golden-diff",
        .ValueName = "<PNG>",
        .Help = "Save the --golden difference heatmap",
        .Group = ImageOutput,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.GoldenDiffPath = std::string(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--write-movie",
        .ValueName = "<DIR>",
        .Help = "Offline movie on the deterministic clock: <DIR>/frame_NNNNNN.png + audio.wav\n"
                "+ movie.json, headless (renders; --frames default: 15 s of frames).\n"
                "MP4: python scripts/encode_movie.py <DIR>",
        .Group = ImageOutput,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.MovieDirectory = std::string(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--inspect",
        .ValueName = "",
        .Help = "Print Runtime::Inspect() JSON to stdout on exit",
        .Group = ImageOutput,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.PrintInspectJson = true;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--agent-port",
        .ValueName = "<PORT>",
        .Help = "Serve agent JSON-RPC on 127.0.0.1:<PORT> (0 = any free port)",
        .Group = Agent,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            u16 Port = 0;
            if (core::Result<void> Read = ReadNumber("--agent-port", Value, Port); !Read) {
                return Read;
            }
            Options.AgentPort = Port;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--connect-port",
        .ValueName = "<PORT>",
        .Help = "Send --rpc/--rpc-file or bridge --mcp to the running engine on <PORT>\n"
                "instead of starting one",
        .Group = Agent,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            return ReadPositiveNumber("--connect-port", Value, Options.ConnectPort);
        },
    },
    LaunchFlag{
        .Name = "--connect-running",
        .ValueName = "",
        .Help = "Like --connect-port, to the newest engine running on this machine (a window\n"
                "run serves agents); with --mcp it finds the engine again after a restart",
        .Group = Agent,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.ConnectRunning = true;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--agent-token",
        .ValueName = "<TOKEN>",
        .Help = "Token for --connect-port (default: PLANA_AGENT_TOKEN or the token file the\n"
                "engine on that port wrote)",
        .Group = Agent,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.AgentToken = std::string(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--rpc",
        .ValueName = "<JSON>",
        .Help = "Run one JSON-RPC request and print its response (repeatable)",
        .Group = Agent,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.InlineRpcCommands.emplace_back(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--rpc-file",
        .ValueName = "<FILE>",
        .Help = "Run the JSON-RPC requests of a file, one per line ('#' lines skipped)",
        .Group = Agent,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.RpcFilePath = std::string(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--mcp",
        .ValueName = "",
        .Help = "Serve the Model Context Protocol over stdio",
        .Group = Agent,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.RunMcpStdio = true;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--help",
        .ValueName = "",
        .Help = "Show this help (also -h)",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.ShowHelp = true;
            return {};
        },
    },
    LaunchFlag{
        .Name = "-h",
        .ValueName = "",
        .Help = "",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.ShowHelp = true;
            return {};
        },
    },
};

const LaunchFlag* FindFlag(std::string_view Name) {
    for (const LaunchFlag& Flag : LaunchFlagTable) {
        if (Flag.Name == Name) {
            return &Flag;
        }
    }
    return nullptr;
}

std::string_view GetGroupTitle(LaunchFlagGroup Group) {
    switch (Group) {
        case LaunchFlagGroup::WindowAndRendering:
            return "Window and rendering";
        case LaunchFlagGroup::SceneAndContent:
            return "Scene and content";
        case LaunchFlagGroup::FramesAndDeterminism:
            return "Frames, determinism and logging";
        case LaunchFlagGroup::ImageOutput:
            return "Image, movie and state output (development builds)";
        case LaunchFlagGroup::Agent:
            return "Agent control: JSON-RPC and MCP (development builds)";
    }
    return "";
}

// Defaults that depend on other options (see LaunchOptions) and combinations that cannot run.
core::Result<void> ResolveOptions(LaunchOptions& Options) {
    const bool WritesImages =
        !Options.CapturePath.empty() || !Options.GoldenPath.empty() || !Options.MovieDirectory.empty();
    if (WritesImages) {
        Options.Render = true;
    }
    if (Options.ConnectRunning && Options.ConnectPort != 0u) {
        return core::Fail(core::ErrorCode::Refused, "--connect-running finds the engine itself; drop --connect-port");
    }
    if (Options.FrameRateHz > 0u && Options.Mode != runtime::RuntimeMode::Headless) {
        return core::Fail(
            core::ErrorCode::Refused,
            "--frame-rate sets the headless deterministic clock; a window follows the display"
        );
    }
    if (!Options.MovieDirectory.empty()) {
        if (Options.Mode != runtime::RuntimeMode::Headless || Options.RunMcpStdio) {
            return core::Fail(
                core::ErrorCode::Refused,
                "--write-movie runs headless; drop --window, --devtools and --mcp"
            );
        }
        // Without --frames the movie runs DefaultMovieDurationSec at its frame rate (GetMovieFrames), known once the
        // game's tick rate is.
        if (Options.Frames == 0u) {
            return core::Fail(core::ErrorCode::Refused, "--write-movie needs --frames of at least 1");
        }
    }
    if (!Options.Frames.has_value() && Options.MovieDirectory.empty()) {
        const bool RunsRequests =
            Options.RunMcpStdio || !Options.InlineRpcCommands.empty() || !Options.RpcFilePath.empty();
        Options.Frames = (Options.Mode == runtime::RuntimeMode::Headless && !RunsRequests) ? 1u : 0u;
    }
    if (Options.GetFrames() > std::numeric_limits<u64>::max() - Options.WarmupFrames) {
        return core::Fail(core::ErrorCode::Refused, "--frames plus --warmup-frames overflows the frame counter");
    }
    return {};
}

}  // namespace

std::span<const LaunchFlag> GetLaunchFlags() {
    return LaunchFlagTable;
}

core::Result<LaunchOptions> ParseArgs(std::span<const std::string_view> Args, LaunchBuild Build) {
    LaunchOptions Options{};
    for (usize Index = 0; Index < Args.size(); ++Index) {
        const std::string_view Arg = Args[Index];
        const LaunchFlag* Flag = FindFlag(Arg);
        if (Flag == nullptr) {
            return core::Fail(core::ErrorCode::NotFound, std::format("Unknown option '{}' (see --help)", Arg));
        }
        if (Flag->DevelopmentOnly && Build == LaunchBuild::Shipping) {
            return core::Fail(
                core::ErrorCode::Unsupported,
                std::format("{} is a development option; shipping builds do not have it", Arg)
            );
        }
        std::string_view Value;
        if (!Flag->ValueName.empty()) {
            if (Index + 1 >= Args.size()) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("{} needs a value {}", Arg, Flag->ValueName)
                );
            }
            Value = Args[++Index];
        }
        if (core::Result<void> Applied = Flag->Apply(Options, Value); !Applied) {
            return core::Fail(std::move(Applied).error());
        }
        if (Options.ShowHelp) {
            return Options;
        }
    }
    if (core::Result<void> Resolved = ResolveOptions(Options); !Resolved) {
        return core::Fail(std::move(Resolved).error());
    }
    // A development window serves agents, so a separately opened one finds it (--connect-running); shipping never does.
    if (Build == LaunchBuild::Development && Options.Mode == runtime::RuntimeMode::Window &&
        !Options.AgentPort.has_value()) {
        Options.AgentPort = 0;
    }
    return Options;
}

std::string GetUsageText(LaunchBuild Build) {
    constexpr usize NameColumn = 30;
    std::string Text =
        "Usage: <executable> [options]\n"
        "\n"
        "With no options at all (a double-click) the executable opens a maximized window:\n"
        "a game on its default scene, plana.exe on an empty world.\n";
    std::optional<LaunchFlagGroup> CurrentGroup;
    for (const LaunchFlag& Flag : GetLaunchFlags()) {
        if (Flag.Help.empty() || (Flag.DevelopmentOnly && Build == LaunchBuild::Shipping)) {
            continue;
        }
        if (CurrentGroup != Flag.Group) {
            CurrentGroup = Flag.Group;
            Text += std::format("\n{}:\n", GetGroupTitle(Flag.Group));
        }
        std::string Head = std::format("  {}", Flag.Name);
        if (!Flag.ValueName.empty()) {
            Head += std::format(" {}", Flag.ValueName);
        }
        std::string_view Help = Flag.Help;
        bool FirstLine = true;
        while (!Help.empty()) {
            const usize LineEnd = Help.find('\n');
            const std::string_view Line = Help.substr(0, LineEnd);
            if (FirstLine && Head.size() + 1 < NameColumn) {
                Text += std::format("{:<{}}{}\n", Head, NameColumn, Line);
            } else {
                if (FirstLine) {
                    Text += Head + "\n";
                }
                Text += std::format("{:<{}}{}\n", "", NameColumn, Line);
            }
            FirstLine = false;
            Help = LineEnd == std::string_view::npos ? std::string_view{} : Help.substr(LineEnd + 1);
        }
    }
    return Text;
}

std::vector<std::string> ComposeArgs(
    std::span<const std::string_view> Args,
    std::string_view DefaultScene,
    bool BareRunOpensWindow
) {
    std::vector<std::string> Out(Args.begin(), Args.end());
    if (Args.empty() && BareRunOpensWindow) {
        Out = {"--window", "--maximized"};
    }
    bool HasScene = false;
    bool WantsHelp = false;
    for (const std::string_view Arg : Args) {
        HasScene = HasScene || Arg == "--scene";
        WantsHelp = WantsHelp || Arg == "--help" || Arg == "-h";
    }
    if (!HasScene && !WantsHelp && !DefaultScene.empty()) {
        Out.emplace_back("--scene");
        Out.emplace_back(DefaultScene);
    }
    return Out;
}

std::vector<std::string> ComposeArgs(i32 Argc, char** Argv, std::string_view DefaultScene, bool BareRunOpensWindow) {
    std::vector<std::string_view> Args;
    for (i32 Index = 1; Index < Argc; ++Index) {
        Args.emplace_back(Argv[Index]);
    }
    return ComposeArgs(Args, DefaultScene, BareRunOpensWindow);
}

void ApplyLogLevels(const LaunchOptions& Options) {
    for (const LogLevelOverride& Override : Options.LogLevels) {
        if (Override.Category.has_value()) {
            core::Logger::SetMinLevel(*Override.Category, Override.Level);
        } else {
            core::Logger::SetMinLevel(Override.Level);
        }
    }
}

runtime::RuntimeConfig BuildRuntimeConfig(
    const LaunchOptions& Options,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project
) {
    runtime::RuntimeConfig Config{};
    Config.Project = Project;
    if (Options.TickRateHz > 0u) {
        Config.Project.FixedTickHz = Options.TickRateHz;
    }
    Config.InstanceName = Options.InstanceName;
    Config.Mode = Options.Mode;
    Config.Graphics = Options.Render ? runtime::GraphicsMode::Enabled : runtime::GraphicsMode::Auto;
    Config.EnableGpuValidation = Options.EnableValidation;
    Config.ContentRootDirectory = Options.ContentRootDirectory;
    Config.GameContentRootDirectory = Options.GameContentRootDirectory;
    Config.InitialScenePath = Options.SceneFilePath;
    Config.CaptureDirectory = Options.CaptureDirectory;
    Config.EnableHotReload = Options.EnableHotReload;
    Config.UiLanguage = Options.UiLanguage;
    Config.UiPseudoLocalized = Options.UiPseudoLocalized;
    Config.EnableAgentIpc = Options.AgentPort.has_value();
    Config.AgentIpcPort = Options.AgentPort.value_or(0);
    Config.Window.Width = Options.Width;
    Config.Window.Height = Options.Height;
    Config.Window.Maximized = Options.Maximized;
    Config.RandomSeed = Options.Seed;
    Config.WorkerThreads = Options.WorkerThreads;
    // --frames counts measured frames; warm-up frames run first. MaxFrames == 0 runs until quit, so warm-up only
    // extends a bounded run.
    Config.MaxFrames = Options.GetFrames() > 0 ? Options.GetFrames() + Options.WarmupFrames : 0u;
    Config.TimingWarmupFrames = Options.WarmupFrames;
    Config.DeterministicFrameDeltaSec = Options.FrameRateHz > 0u ? 1.0 / static_cast<f64>(Options.FrameRateHz) : 0.0;
    Config.GameModule = GameModule;
    Config.EnableFrameReadback = !Options.MovieDirectory.empty();
    return Config;
}

u64 GetMovieFrames(const LaunchOptions& Options, const runtime::RuntimeConfig& Config) noexcept {
    if (Options.Frames.has_value()) {
        return *Options.Frames;
    }
    return static_cast<u64>(std::llround(DefaultMovieDurationSec / Config.GetDeterministicFrameSec()));
}

bool StartRuntime(
    runtime::Runtime& EngineRuntime,
    const LaunchOptions& Options,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project
) {
    if (!EngineRuntime.Initialize(BuildRuntimeConfig(Options, GameModule, Project))) {
        PLANA_LOG_ERROR(Launch, "Failed to initialize the runtime");
        return false;
    }
    if (Options.SceneFilePath.empty()) {
        EngineRuntime.ClearWorldScene("empty");
    }
    return true;
}

}  // namespace plana::launch
