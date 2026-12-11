#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Log.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/GameProjectConfig.h"
#include "plana/runtime/Runtime.h"

namespace plana::gameplay {
class IGameModule;
}

// Command-line options of every Plana executable (plana.exe and game executables) and the shipping game entry point.
// All options are defined once in the option table (GetLaunchFlags); parsing and --help both read it. Development
// builds run executables through plana::cli (tools/cli), which adds the agent, DevTools and image outputs on top of
// these options; a PLANA_SHIPPING game executable runs RunGame below and refuses development-only options.
namespace plana::launch {

// Which executable parses the arguments: Development accepts every option, Shipping refuses the ones marked
// DevelopmentOnly in the option table.
enum class LaunchBuild : u8 {
    Development,
    Shipping,
};

// One --log-level value: "debug" sets every category, "Physics=debug" one category.
struct LogLevelOverride {
    std::optional<core::LogCategory> Category;
    core::LogLevel Level = core::LogLevel::Info;
};

// Length of a --write-movie run when --frames is not given (frames = this times the movie's frame rate).
inline constexpr f64 DefaultMovieDurationSec = 15.0;

// Parsed options. Each field is set by one option of the table; the comment names it.
struct LaunchOptions {
    runtime::RuntimeMode Mode = runtime::RuntimeMode::Headless;  // --window (and --devtools)
    bool LaunchDevTools = false;  // --devtools
    bool Render = false;  // --render (always on in a window)
    bool EnableValidation = true;  // --no-validation
    bool Maximized = false;  // --maximized
    u32 Width = 1280;  // --width
    u32 Height = 720;  // --height

    std::string SceneFilePath;  // --scene; empty = an empty world
    std::string ContentRootDirectory;  // --content-root
    std::string GameContentRootDirectory;  // --game-content-root
    std::string CaptureDirectory;  // --capture-dir
    bool EnableHotReload = true;  // --no-hot-reload
    std::string UiLanguage;  // --language; empty = the project's default language
    bool UiPseudoLocalized = false;  // --pseudo-localize

    // --frames: measured frames, 0 = run until closed. Unset: 1 headless, 0 in a window or with --mcp/--rpc/--rpc-file,
    // unset with --write-movie (GetMovieFrames).
    std::optional<u64> Frames;
    u64 WarmupFrames = 0;  // --warmup-frames
    u32 FrameRateHz = 0;  // --frame-rate; 0 = the fixed tick rate (one tick per frame)
    u32 TickRateHz = 0;  // --tick-rate; 0 = the game's fixed_tick_hz
    u64 Seed = runtime::DefaultRandomSeed;  // --seed
    u32 WorkerThreads = 0;  // --threads
    std::string InstanceName = "plana-0";  // --instance
    std::vector<LogLevelOverride> LogLevels;  // --log-level, in command-line order (later ones win)

    std::string CapturePath;  // --capture
    std::string GoldenPath;  // --golden
    std::string GoldenDiffPath;  // --golden-diff
    std::string MovieDirectory;  // --write-movie
    bool PrintInspectJson = false;  // --inspect

    // --agent-port (0 = any free port); a development window run serves on any free port without it, so a separately
    // opened agent finds the running engine (--connect-running).
    std::optional<u16> AgentPort;
    u16 ConnectPort = 0;  // --connect-port
    bool ConnectRunning = false;  // --connect-running
    std::string AgentToken;  // --agent-token
    bool RunMcpStdio = false;  // --mcp
    std::vector<std::string> InlineRpcCommands;  // --rpc
    std::string RpcFilePath;  // --rpc-file

    bool ShowHelp = false;  // -h, --help

    // Frames resolved from the rules above.
    [[nodiscard]] u64 GetFrames() const noexcept {
        return Frames.value_or(0);
    }
};

enum class LaunchFlagGroup : u8 {
    WindowAndRendering,
    SceneAndContent,
    FramesAndDeterminism,
    ImageOutput,
    Agent,
};

// One row of the option table.
struct LaunchFlag {
    std::string_view Name;  // "--window"
    std::string_view ValueName;  // "<PX>"; empty for a switch without a value
    std::string_view Help;  // one or more lines, without the leading indent
    LaunchFlagGroup Group = LaunchFlagGroup::WindowAndRendering;
    // Refused by shipping game executables (LaunchBuild::Shipping): agent, DevTools and verification outputs.
    bool DevelopmentOnly = false;
    // Stores Value (empty for a switch) in Options; fails (InvalidData) on a bad value.
    core::Result<void> (*Apply)(LaunchOptions& Options, std::string_view Value) = nullptr;
};

// The option table, in --help order.
[[nodiscard]] std::span<const LaunchFlag> GetLaunchFlags();

// Parses Args (without the executable name) against the option table and resolves the defaults described on
// LaunchOptions. An unknown option is NotFound, an option Build does not offer Unsupported, a missing or bad value
// InvalidData and options that cannot run together Refused.
[[nodiscard]] core::Result<LaunchOptions> ParseArgs(
    std::span<const std::string_view> Args,
    LaunchBuild Build = LaunchBuild::Development
);
// --help text generated from the option table (Shipping lists only the options it accepts).
[[nodiscard]] std::string GetUsageText(LaunchBuild Build = LaunchBuild::Development);

// The arguments an executable runs with: a bare launch (no arguments, e.g. a double-click) opens a maximized window
// when BareRunOpensWindow is set, and `--scene DefaultScene` is added unless Args name a scene or ask for help.
// plana.exe passes an empty DefaultScene (an empty world); a game passes its plana_project.json default_scene.
[[nodiscard]] std::vector<std::string> ComposeArgs(
    std::span<const std::string_view> Args,
    std::string_view DefaultScene,
    bool BareRunOpensWindow
);
// ComposeArgs over main()'s Argc/Argv (Argv[0] skipped).
[[nodiscard]] std::vector<std::string> ComposeArgs(
    i32 Argc,
    char** Argv,
    std::string_view DefaultScene,
    bool BareRunOpensWindow
);

// Sets the logger's minimum levels from --log-level.
void ApplyLogLevels(const LaunchOptions& Options);
// RuntimeConfig for Options with GameModule attached (nullptr: plana.exe without game rules) and the game's project
// settings (the defaults: plana.exe without a game); --tick-rate replaces Project.FixedTickHz.
[[nodiscard]] runtime::RuntimeConfig BuildRuntimeConfig(
    const LaunchOptions& Options,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project = {}
);
// Frames --write-movie saves: --frames, or DefaultMovieDurationSec at the frame rate Config runs.
[[nodiscard]] u64 GetMovieFrames(const LaunchOptions& Options, const runtime::RuntimeConfig& Config) noexcept;
// Initializes EngineRuntime from Options and, without --scene, starts it on an empty world. False when the runtime
// could not start (already logged).
[[nodiscard]] bool StartRuntime(
    runtime::Runtime& EngineRuntime,
    const LaunchOptions& Options,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project
);

// Entry point of a PLANA_SHIPPING game executable (generated by plana_add_game_project): composes and parses the
// arguments as LaunchBuild::Shipping, runs the game and returns the process exit code (0 ok, 1 runtime failure,
// 2 bad arguments).
[[nodiscard]] i32 RunGame(
    i32 Argc,
    char** Argv,
    gameplay::IGameModule& GameModule,
    const runtime::GameProjectConfig& Project
);

}  // namespace plana::launch
