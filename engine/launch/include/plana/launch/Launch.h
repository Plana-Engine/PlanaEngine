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

namespace plana::launch {

enum class LaunchBuild : u8 {
    Development,
    Shipping,
};

struct LogLevelOverride {
    std::optional<core::LogCategory> Category;
    core::LogLevel Level = core::LogLevel::Info;
};

inline constexpr f64 DefaultMovieDurationSec = 15.0;

struct LaunchOptions {
    runtime::RuntimeMode Mode = runtime::RuntimeMode::Headless;  // --window (and --editor)
    bool LaunchEditor = false;  // --editor
    std::string AiChatDirectory;  // --ai-chat-dir; empty = the default
    bool Render = false;  // --render (always on in a window)
    bool EnableValidation = true;  // --no-validation
    bool Maximized = false;  // --maximized
    u32 Width = 1280;  // --width
    u32 Height = 720;  // --height

    std::string SceneFilePath;  // --scene; empty = an empty world
    std::string UiScreenPath;  // --ui-screen; empty = no screen
    std::string ContentRootDirectory;  // --content-root
    std::string GameContentRootDirectory;  // --game-content-root
    std::string CaptureDirectory;  // --capture-dir
    std::string SaveDirectory;  // --save-dir
    bool EnableHotReload = true;  // --no-hot-reload
    std::string UiLanguage;  // --language; empty = the project's default language
    bool UiPseudoLocalized = false;  // --pseudo-localize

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
    std::string ShaderCookDirectory;  // --cook-shaders
    bool PrintInspectJson = false;  // --inspect

    std::optional<u16> AgentPort;
    bool RunMcpStdio = false;  // --mcp
    std::vector<std::string> InlineRpcCommands;  // --rpc
    std::string RpcFilePath;  // --rpc-file

    bool ShowHelp = false;  // -h, --help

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

struct LaunchFlag {
    std::string_view Name;  // "--window"
    std::string_view ValueName;  // "<PX>"; empty for a switch without a value
    std::string_view Help;  // one or more lines, without the leading indent
    LaunchFlagGroup Group = LaunchFlagGroup::WindowAndRendering;
    bool DevelopmentOnly = false;
    core::Result<void> (*Apply)(LaunchOptions& Options, std::string_view Value) = nullptr;
};

[[nodiscard]] std::span<const LaunchFlag> GetLaunchFlags();

[[nodiscard]] core::Result<LaunchOptions> ParseArgs(
    std::span<const std::string_view> Args,
    LaunchBuild Build = LaunchBuild::Development
);
[[nodiscard]] std::string GetUsageText(LaunchBuild Build = LaunchBuild::Development);

[[nodiscard]] std::vector<std::string> ComposeArgs(
    std::span<const std::string_view> Args,
    std::string_view DefaultScene,
    bool BareRunOpensWindow
);
[[nodiscard]] std::vector<std::string> ComposeArgs(
    i32 Argc,
    char** Argv,
    std::string_view DefaultScene,
    bool BareRunOpensWindow
);

void ApplyLogLevels(const LaunchOptions& Options);
[[nodiscard]] runtime::RuntimeConfig BuildRuntimeConfig(
    const LaunchOptions& Options,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project = {}
);
[[nodiscard]] u64 GetMovieFrames(const LaunchOptions& Options, const runtime::RuntimeConfig& Config) noexcept;
[[nodiscard]] core::Result<void> StartRuntime(
    runtime::Runtime& EngineRuntime,
    const LaunchOptions& Options,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project
);

[[nodiscard]] i32 RunGame(
    i32 Argc,
    char** Argv,
    gameplay::IGameModule& GameModule,
    const runtime::GameProjectConfig& Project
);

}  // namespace plana::launch
