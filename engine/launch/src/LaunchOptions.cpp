#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/core/ClosestName.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/PersonId.h"
#include "plana/launch/Launch.h"

namespace plana::launch {

namespace {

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
    const std::optional<core::LogLevel> Level = core::ParseLogLevel(LevelName);
    if (!Level) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("Unknown log level '{}' in --log-level (debug, info, warn, error, fatal)", LevelName)
        );
    }
    Override.Level = *Level;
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
    Options.ScenePath = std::string(Value);
    return {};
}

core::Result<void> ReadUiScreen(LaunchOptions& Options, std::string_view Value) {
    if (!Value.ends_with(".ui.json")) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("--ui-screen needs a screen file (a path ending in .ui.json), got '{}'", Value)
        );
    }
    Options.UiScreenPath = std::string(Value);
    return {};
}

template <auto Field>
core::Result<void> SetText(LaunchOptions& Options, std::string_view Value) {
    Options.*Field = std::string(Value);
    return {};
}

template <auto Field>
core::Result<void> TurnOn(LaunchOptions& Options, std::string_view) {
    Options.*Field = true;
    return {};
}

using enum LaunchFlagGroup;

constexpr auto LaunchFlagTable = std::to_array<LaunchFlag>({
    LaunchFlag{
        .Name = "--help",
        .ValueName = "",
        .Help = "Show this help (also -h)",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .NeedsNoWindow = true,
        .Apply = TurnOn<&LaunchOptions::ShowHelp>,
    },
    LaunchFlag{
        .Name = "-h",
        .ValueName = "",
        .Help = "",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .NeedsNoWindow = true,
        .Apply = TurnOn<&LaunchOptions::ShowHelp>,
    },
    LaunchFlag{
        .Name = "--window",
        .ValueName = "",
        .Help = "Open a window. A build with a window does so by itself unless told to run on its own, as with\n"
                "--frames or --render",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.Mode = runtime::RuntimeMode::Window;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--editor",
        .ValueName = "",
        .Help = "Open Editor (viewport, Outliner, Details, AI chat) in a window; implies --window",
        .Group = WindowAndRendering,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.LaunchEditor = true;
            Options.Mode = runtime::RuntimeMode::Window;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--ai-chat-dir",
        .ValueName = "<DIR>",
        .Help = "Folder of the Editor AI chat's state (default <exe dir>/ai_chat, or ai_chat_2... when another Editor\n"
                "holds it); a rebuild-and-restart passes it on",
        .Group = WindowAndRendering,
        .DevelopmentOnly = true,
        .Apply = SetText<&LaunchOptions::AiChatDirectory>,
    },
    LaunchFlag{
        .Name = "--after-crash",
        .ValueName = "<PID>",
        .Help = "The Editor passes this when it starts again after its process <PID> crashed: restores the unsaved\n"
                "edits and gives the crash report to the AI chat",
        .Group = WindowAndRendering,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            u32 Process = 0;
            if (core::Result<void> Read = ReadNumber("--after-crash", Value, Process); !Read) {
                return Read;
            }
            Options.CrashedProcessId = Process;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--after-restart",
        .ValueName = "<PID>",
        .Help = "The Editor passes this when it starts itself again after a rebuild: waits until its process <PID>\n"
                "has exited",
        .Group = WindowAndRendering,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            u32 Process = 0;
            if (core::Result<void> Read = ReadNumber("--after-restart", Value, Process); !Read) {
                return Read;
            }
            Options.RestartedProcess = Process;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--takes-over",
        .ValueName = "<PID>",
        .Help = "The Editor passes this to the one that opens another game's scene in its place: once the scene is\n"
                "open, process <PID> closes",
        .Group = WindowAndRendering,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            u32 Process = 0;
            if (core::Result<void> Read = ReadNumber("--takes-over", Value, Process); !Read) {
                return Read;
            }
            Options.ReplacedProcess = Process;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--render",
        .ValueName = "",
        .Help = "Render headless frames offscreen (a window always renders)",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .NeedsNoWindow = true,
        .Apply = TurnOn<&LaunchOptions::RenderHeadless>,
    },
    LaunchFlag{
        .Name = "--no-validation",
        .ValueName = "",
        .Help = "Turn off the Vulkan validation layers (shipping games never turn them on)",
        .Group = WindowAndRendering,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.EnableValidation = false;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--maximized",
        .ValueName = "",
        .Help = "Open the window maximized. Needs --window or --editor",
        .Group = WindowAndRendering,
        .DevelopmentOnly = false,
        .Apply = TurnOn<&LaunchOptions::Maximized>,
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
        .Name = "--ui-screen",
        .ValueName = "<SCREEN>",
        .Help = "UI screen to show (a .ui.json under engine:// or game://); with hot reload on, saving the file\n"
                "shows the change at once. Needs --window or --render",
        .Group = SceneAndContent,
        .DevelopmentOnly = true,
        .Apply = ReadUiScreen,
    },
    LaunchFlag{
        .Name = "--content-root",
        .ValueName = "<DIR>",
        .Help = "Folder behind engine:// (default: the content/ found next to the executable)",
        .Group = SceneAndContent,
        .DevelopmentOnly = false,
        .Apply = SetText<&LaunchOptions::ContentRootDirectory>,
    },
    LaunchFlag{
        .Name = "--game-content-root",
        .ValueName = "<DIR>",
        .Help = "Folder behind game:// (default: the game project's content/)",
        .Group = SceneAndContent,
        .DevelopmentOnly = false,
        .Apply = SetText<&LaunchOptions::GameContentRootDirectory>,
    },
    LaunchFlag{
        .Name = "--capture-dir",
        .ValueName = "<DIR>",
        .Help = "Folder behind the writable capture/ mount (default <repo>/scratch/captures)",
        .Group = SceneAndContent,
        .DevelopmentOnly = true,
        .Apply = SetText<&LaunchOptions::CaptureDirectory>,
    },
    LaunchFlag{
        .Name = "--save-dir",
        .ValueName = "<DIR>",
        .Help = "Folder behind the writable save/ mount (default <repo>/scratch/saves/<game>)",
        .Group = SceneAndContent,
        .DevelopmentOnly = true,
        .Apply = SetText<&LaunchOptions::SaveDirectory>,
    },
    LaunchFlag{
        .Name = "--language",
        .ValueName = "<CODE>",
        .Help = "Language the UI shows: its localization/<CODE>.json string tables (default: the project's default "
                "language)",
        .Group = SceneAndContent,
        .DevelopmentOnly = false,
        .Apply = SetText<&LaunchOptions::UiLanguage>,
    },
    LaunchFlag{
        .Name = "--pseudo-localize",
        .ValueName = "",
        .Help = "Show every UI string 40% longer and between [ ], to find text that would not fit",
        .Group = SceneAndContent,
        .DevelopmentOnly = true,
        .Apply = TurnOn<&LaunchOptions::UiPseudoLocalized>,
    },
    LaunchFlag{
        .Name = "--no-hot-reload",
        .ValueName = "",
        .Help = "Do not watch scene, Tuning and shader files (benchmarks; shipping games never watch them)",
        .Group = SceneAndContent,
        .DevelopmentOnly = true,
        .Apply = [](LaunchOptions& Options, std::string_view) -> core::Result<void> {
            Options.EnableHotReload = false;
            return {};
        },
    },
    LaunchFlag{
        .Name = "--check-content",
        .ValueName = "",
        .Help = "Read every JSON file of engine:// and game:// as the game would, print each wrong one with the\n"
                "field and the names it may have, and exit (1 when a file is wrong). Loads no scene",
        .Group = SceneAndContent,
        .DevelopmentOnly = false,
        .NeedsNoWindow = true,
        .Apply = TurnOn<&LaunchOptions::CheckContent>,
    },
    LaunchFlag{
        .Name = "--frames",
        .ValueName = "<N>",
        .Help = "Run N frames and exit; 0 runs until the window closes\n"
                "(default: 1 headless, 0 in a window or with --agent-port, --host, --join, --mcp, --rpc, --rpc-file)",
        .Group = FramesAndDeterminism,
        .DevelopmentOnly = false,
        .NeedsNoWindow = true,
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
        .NeedsNoWindow = true,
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
        .NeedsNoWindow = true,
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
        .Help = "Seed of the simulation's random numbers (decimal or 0x hex).\n"
                "Without it every play in a window or the Editor draws a new one and logs it; runs that are\n"
                "headless, take requests or stop after --frames repeat one fixed seed",
        .Group = FramesAndDeterminism,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            return ReadNumber("--seed", Value, Options.Seed.emplace());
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
        .Name = "--host",
        .ValueName = "<PORT>",
        .Help = "Host a multiplayer game on this UDP port (0 = any free port, logged)",
        .Group = Multiplayer,
        .DevelopmentOnly = false,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            return ReadNumber("--host", Value, Options.HostPort.emplace());
        },
    },
    LaunchFlag{
        .Name = "--join",
        .ValueName = "<ADDRESS>",
        .Help = "Join the multiplayer game at this IP address: 192.168.0.5, 192.168.0.5:7777 or localhost",
        .Group = Multiplayer,
        .DevelopmentOnly = false,
        .Apply = SetText<&LaunchOptions::JoinAddress>,
    },
    LaunchFlag{
        .Name = "--player",
        .ValueName = "<NAME>",
        .Help = "Play as the person of this name instead of this PC's own, to join a game from a second window on\n"
                "the same PC. The same name is the same person every time",
        .Group = Multiplayer,
        .DevelopmentOnly = true,
        .Apply = SetText<&LaunchOptions::PlayerName>,
    },
    LaunchFlag{
        .Name = "--capture",
        .ValueName = "<PNG>",
        .Help = "Save the last frame as a PNG with capture metadata (renders)",
        .Group = ImageOutput,
        .DevelopmentOnly = true,
        .NeedsNoWindow = true,
        .Apply = SetText<&LaunchOptions::CapturePath>,
    },
    LaunchFlag{
        .Name = "--write-movie",
        .ValueName = "<DIR>",
        .Help = "Offline movie on the deterministic clock: <DIR>/frame_NNNNNN.png + audio.wav\n"
                "+ movie.json, headless (renders; --frames default: 15 s of frames).\n"
                "MP4: python scripts/capture/encode_movie.py <DIR>",
        .Group = ImageOutput,
        .DevelopmentOnly = true,
        .NeedsNoWindow = true,
        .Apply = SetText<&LaunchOptions::MovieDirectory>,
    },
    LaunchFlag{
        .Name = "--cook-shaders",
        .ValueName = "<DIR>",
        .Help = "Compile every renderer shader, and the custom shaders of the engine and of the\n"
                "--game-content-root game, into <DIR> as the SPIR-V a shipping build reads\n"
                "(<shipping executable dir>/shaders/cooked), then exit",
        .Group = ImageOutput,
        .DevelopmentOnly = true,
        .NeedsNoWindow = true,
        .Apply = SetText<&LaunchOptions::ShaderCookDirectory>,
    },
    LaunchFlag{
        .Name = "--inspect",
        .ValueName = "",
        .Help = "Print Runtime::Inspect() JSON, with the perf_inspect result under \"performance\", to stdout on exit",
        .Group = ImageOutput,
        .DevelopmentOnly = true,
        .NeedsNoWindow = true,
        .Apply = TurnOn<&LaunchOptions::PrintInspectJson>,
    },
    LaunchFlag{
        .Name = "--agent-port",
        .ValueName = "<PORT>",
        .Help = "Serve agent JSON-RPC on 127.0.0.1:<PORT> (0 = any free port); without a window and --frames it runs\n"
                "until engine_quit, and the game moves only when sim_step asks",
        .Group = Agent,
        .DevelopmentOnly = true,
        .NeedsNoWindow = true,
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
        .Name = "--rpc",
        .ValueName = "<JSON>",
        .Help = "Run one JSON-RPC request and print its response (repeatable)",
        .Group = Agent,
        .DevelopmentOnly = true,
        .NeedsNoWindow = true,
        .Apply = [](LaunchOptions& Options, std::string_view Value) -> core::Result<void> {
            Options.InlineRpcRequests.emplace_back(Value);
            return {};
        },
    },
    LaunchFlag{
        .Name = "--rpc-file",
        .ValueName = "<FILE>",
        .Help = "Run the JSON-RPC requests of a file, one per line ('#' lines skipped)",
        .Group = Agent,
        .DevelopmentOnly = true,
        .NeedsNoWindow = true,
        .Apply = SetText<&LaunchOptions::RpcFilePath>,
    },
    LaunchFlag{
        .Name = "--mcp",
        .ValueName = "",
        .Help = "Serve the Model Context Protocol over stdio",
        .Group = Agent,
        .DevelopmentOnly = true,
        .NeedsNoWindow = true,
        .Apply = TurnOn<&LaunchOptions::RunMcpStdio>,
    },
});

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
        case LaunchFlagGroup::Multiplayer:
            return "Multiplayer";
        case LaunchFlagGroup::ImageOutput:
            return "Image, movie and state output (development builds)";
        case LaunchFlagGroup::Agent:
            return "Agent control: JSON-RPC and MCP (development builds)";
    }
    std::unreachable();
}

[[nodiscard]] std::string_view WithoutDashes(std::string_view Option) {
    return Option.substr(std::min(Option.find_first_not_of('-'), Option.size()));
}

std::string DescribeUnknownOption(std::string_view Name, LaunchBuild Build) {
    std::vector<std::string_view> Known;
    for (const LaunchFlag& Flag : LaunchFlagTable) {
        if (!Flag.Help.empty() && (Build == LaunchBuild::Development || !Flag.DevelopmentOnly)) {
            Known.push_back(WithoutDashes(Flag.Name));
        }
    }
    const std::string_view Closest = core::FindClosestName(WithoutDashes(Name), Known);
    return std::format(
        "unknown option '{}'{} (--help lists every option)",
        Name,
        Closest.empty() ? std::string{} : std::format("; did you mean '--{}'?", Closest)
    );
}

core::Result<void> ResolveOptions(LaunchOptions& Options) {
    if (Options.CheckContent) {
        Options.Mode = runtime::RuntimeMode::Headless;
        // A wrong start scene is one of the files to report, not a reason to stop before the check.
        Options.ScenePath.clear();
        Options.UiScreenPath.clear();
    }
    const bool WritesImages = !Options.CapturePath.empty() || !Options.MovieDirectory.empty();
    if (WritesImages) {
        Options.RenderHeadless = true;
    }
    const bool HasWindow = Options.Mode == runtime::RuntimeMode::Window;
    if (!Options.UiScreenPath.empty() && !HasWindow && !Options.RenderHeadless) {
        return core::Fail(core::ErrorCode::Refused, "--ui-screen needs --window or --render to show the screen");
    }
    if (Options.Maximized && !HasWindow) {
        return core::Fail(core::ErrorCode::Refused, "--maximized needs --window or --editor");
    }
    if (Options.HostPort.has_value() && !Options.JoinAddress.empty()) {
        return core::Fail(core::ErrorCode::Refused, "--host opens a game and --join enters another; use one of them");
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
                "--write-movie runs headless; drop --window, --editor and --mcp"
            );
        }
        if (Options.Frames == 0u) {
            return core::Fail(core::ErrorCode::Refused, "--write-movie needs --frames of at least 1");
        }
    }
    if (!Options.Frames.has_value() && Options.MovieDirectory.empty()) {
        const bool RunsRequests = Options.RunMcpStdio || Options.AgentPort.has_value() ||
            !Options.InlineRpcRequests.empty() || !Options.RpcFilePath.empty();
        const bool PlaysWithOthers = Options.HostPort.has_value() || !Options.JoinAddress.empty();
        const bool RunsOneFrame = Options.Mode == runtime::RuntimeMode::Headless && !RunsRequests && !PlaysWithOthers;
        Options.Frames = RunsOneFrame ? 1u : 0u;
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
            return core::Fail(core::ErrorCode::NotFound, DescribeUnknownOption(Arg, Build));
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
    if (Build == LaunchBuild::Shipping) {
        Options.EnableValidation = false;
        Options.EnableHotReload = false;
        // Replay and rewind are Editor and agent tools, neither of which a shipped game has.
        Options.InputRecording = runtime::InputRecordingMode::Off;
    }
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
        "A build with a window opens it maximized: a game on its default scene, plana.exe on an empty world.\n";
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

std::vector<std::string> AddDefaultArgs(
    std::span<const std::string_view> Args,
    std::string_view DefaultScene,
    bool CanOpenWindow
) {
    const auto Has = [Args](std::string_view Name) {
        return std::ranges::contains(Args, Name);
    };
    std::vector<std::string> Out(Args.begin(), Args.end());
    const bool NeedsNoWindow = std::ranges::any_of(LaunchFlagTable, [&Has](const LaunchFlag& Flag) {
        return Flag.NeedsNoWindow && Has(Flag.Name);
    });
    if (CanOpenWindow && !NeedsNoWindow && !Has("--window") && !Has("--editor")) {
        Out.emplace_back("--window");
        if (!Has("--width") && !Has("--height") && !Has("--maximized")) {
            Out.emplace_back("--maximized");
        }
    }
    if (!Has("--scene") && !Has("--help") && !Has("-h") && !DefaultScene.empty()) {
        Out.emplace_back("--scene");
        Out.emplace_back(DefaultScene);
    }
    return Out;
}

std::vector<std::string> AddDefaultArgs(i32 Argc, char** Argv, std::string_view DefaultScene, bool CanOpenWindow) {
    std::vector<std::string_view> Args;
    for (i32 Index = 1; Index < Argc; ++Index) {
        Args.emplace_back(Argv[Index]);
    }
    return AddDefaultArgs(Args, DefaultScene, CanOpenWindow);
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

namespace {

[[nodiscard]] bool IsPlayedByPerson(const LaunchOptions& Options) {
    const bool TakesRequests =
        Options.RunMcpStdio || !Options.InlineRpcRequests.empty() || !Options.RpcFilePath.empty();
    return Options.Mode == runtime::RuntimeMode::Window && Options.GetFrames() == 0u && !TakesRequests;
}

}  // namespace

runtime::RuntimeConfig BuildRuntimeConfig(const LaunchOptions& Options, const runtime::GameProjectConfig& Project) {
    runtime::RuntimeConfig Config{};
    Config.Project = Project;
    if (Options.TickRateHz > 0u) {
        Config.Project.FixedTickHz = Options.TickRateHz;
    }
    Config.Mode = Options.Mode;
    // Without a picture the Editor is of no use to a person, so it does not start.
    Config.Graphics = Options.RenderHeadless || Options.LaunchEditor ? runtime::GraphicsMode::Required
                                                                     : runtime::GraphicsMode::WindowOnly;
    Config.EnableGpuValidation = Options.EnableValidation;
    Config.ContentRootDirectory = Options.ContentRootDirectory;
    Config.GameContentRootDirectory = Options.GameContentRootDirectory;
    Config.InitialScenePath = Options.ScenePath;
    Config.StartEmptyWithoutInitialScene = Options.LaunchEditor;
    Config.InitialUiScreenPath = Options.UiScreenPath;
    Config.CaptureDirectory = Options.CaptureDirectory;
    Config.SaveDirectory = Options.SaveDirectory;
    Config.EnableHotReload = Options.EnableHotReload;
    Config.InputRecording = Options.InputRecording;
    Config.GameQuit = Options.LaunchEditor ? runtime::GameQuitMode::StopPlay : runtime::GameQuitMode::EndProgram;
    Config.UiLanguage = Options.UiLanguage;
    Config.UiPseudoLocalized = Options.UiPseudoLocalized;
    Config.EnableAgentIpc = Options.AgentPort.has_value();
    Config.AgentIpcPort = Options.AgentPort.value_or(0);
    Config.Window.Width = Options.Width;
    Config.Window.Height = Options.Height;
    Config.Window.Maximized = Options.Maximized;
    if (Options.Seed.has_value()) {
        Config.RandomSeed = Options.Seed;
    } else if (IsPlayedByPerson(Options)) {
        Config.RandomSeed = std::nullopt;
    }
    Config.MaxFrames = Options.GetFrames() > 0 ? Options.GetFrames() + Options.WarmupFrames : 0u;
    Config.TimingWarmupFrames = Options.WarmupFrames;
    Config.DeterministicFrameDeltaSec = Options.FrameRateHz > 0u ? 1.0 / static_cast<f64>(Options.FrameRateHz) : 0.0;
    if (!Options.PlayerName.empty()) {
        Config.Person = core::PersonId{core::Uuid::FromName("plana://person/" + Options.PlayerName)};
    }
    Config.EnableFrameReadback = !Options.MovieDirectory.empty();
    return Config;
}

u64 GetMovieFrames(const LaunchOptions& Options, const runtime::RuntimeConfig& Config) noexcept {
    if (Options.Frames.has_value()) {
        return *Options.Frames;
    }
    return static_cast<u64>(std::llround(DefaultMovieDurationSec / Config.GetDeterministicFrameSec()));
}

core::Result<void> StartRuntime(
    runtime::Runtime& EngineRuntime,
    const LaunchOptions& Options,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project
) {
    if (core::Result<void> Started = EngineRuntime.Initialize(BuildRuntimeConfig(Options, Project), GameModule);
        !Started) {
        return Started;
    }
    if (Options.ScenePath.empty()) {
        EngineRuntime.ClearWorldScene("empty");
    }
    if (Options.HostPort.has_value()) {
        const core::Result<u16> Hosted = EngineRuntime.HostGame(*Options.HostPort);
        if (!Hosted) {
            return core::Fail(Hosted.error());
        }
    }
    if (!Options.JoinAddress.empty()) {
        return EngineRuntime.JoinGame(Options.JoinAddress);
    }
    return {};
}

}  // namespace plana::launch
