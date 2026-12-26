#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Log.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/ContentCheck.h"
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
    runtime::RuntimeMode Mode = runtime::RuntimeMode::Headless;
    bool LaunchEditor = false;
    std::string AiChatDirectory;
    std::optional<u32> CrashedProcess;
    std::optional<u32> RestartedProcess;
    std::optional<u32> ReplacedProcess;
    bool Render = false;
    bool EnableValidation = true;
    runtime::InputRecordingMode InputRecording = runtime::InputRecordingMode::InputAndKeyframes;
    bool Maximized = false;
    u32 Width = 1280;
    u32 Height = 720;

    std::string SceneFilePath;
    std::string UiScreenPath;
    std::string ContentRootDirectory;
    std::string GameContentRootDirectory;
    std::string CaptureDirectory;
    std::string SaveDirectory;
    bool EnableHotReload = true;
    std::string UiLanguage;
    bool UiPseudoLocalized = false;

    std::optional<u64> Frames;
    u64 WarmupFrames = 0;
    u32 FrameRateHz = 0;
    u32 TickRateHz = 0;
    std::optional<u64> Seed;
    u32 WorkerThreads = 0;
    std::string InstanceName = "plana-0";
    std::vector<LogLevelOverride> LogLevels;

    std::string CapturePath;
    std::string GoldenPath;
    std::string GoldenDiffPath;
    std::string MovieDirectory;
    std::string ShaderCookDirectory;
    bool PrintInspectJson = false;
    bool CheckContent = false;

    std::optional<u16> HostPort;
    std::string JoinAddress;
    std::string PlayerName;

    std::optional<u16> AgentPort;
    bool RunMcpStdio = false;
    std::vector<std::string> InlineRpcCommands;
    std::string RpcFilePath;

    bool ShowHelp = false;

    [[nodiscard]] u64 GetFrames() const noexcept {
        return Frames.value_or(0);
    }
};

enum class LaunchFlagGroup : u8 {
    WindowAndRendering,
    SceneAndContent,
    FramesAndDeterminism,
    Multiplayer,
    ImageOutput,
    Agent,
};

struct LaunchFlag {
    std::string_view Name;
    std::string_view ValueName;
    std::string_view Help;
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
    const runtime::GameProjectConfig& Project = {}
);
[[nodiscard]] u64 GetMovieFrames(const LaunchOptions& Options, const runtime::RuntimeConfig& Config) noexcept;
[[nodiscard]] core::Result<void> StartRuntime(
    runtime::Runtime& EngineRuntime,
    const LaunchOptions& Options,
    gameplay::IGameModule* GameModule,
    const runtime::GameProjectConfig& Project
);

// Prints one line per wrong file and returns the exit code: 0 when every file is right, 1 otherwise.
[[nodiscard]] i32 ReportContentCheck(const runtime::ContentCheck& Check);

[[nodiscard]] i32 RunGame(
    i32 Argc,
    char** Argv,
    gameplay::IGameModule& GameModule,
    const runtime::GameProjectConfig& Project
);

}  // namespace plana::launch
