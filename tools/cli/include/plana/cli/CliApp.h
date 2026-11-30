#pragma once

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Types.h"
#include "plana/render/Renderer.h"
#include "plana/runtime/Runtime.h"

namespace plana::cli {

struct CliOptions {
    std::string InstanceName = "plana-0";
    runtime::RuntimeMode Mode = runtime::RuntimeMode::Headless;
    bool ModeExplicit = false;
    runtime::GraphicsMode Graphics = runtime::GraphicsMode::Auto;
    bool EnableValidation = true;
    bool LaunchInspector = false;
    render::DemoSceneKind DemoScene = render::DemoSceneKind::RotatingCube;
    bool SceneExplicit = false;
    bool StartEmptyWorldScene = false;
    std::string SceneFilePath;
    std::string ContentRootDir;
    std::string TuningConfigPath;

    u64 Frames = 1;
    bool FramesExplicit = false;
    u64 Seed = 0x504C414E415F4D30ULL;
    u32 WorkerThreads = 0;
    f64 TickHz = 60.0;
    u32 Width = 1280;
    u32 Height = 720;
    bool WindowSizeExplicit = false;
    bool Maximized = false;

    std::string CapturePath;
    std::string GoldenPath;
    std::string DiffOutputPath;

    bool EnableAgentIpc = false;
    u16 AgentPort = 0;
    bool AgentServeBlocking = false;
    u16 ConnectPort = 0;
    bool RunMcpStdio = false;
    std::vector<std::string> InlineRpcCommands;
    std::string RpcScriptPath;

    bool PrintInspectJson = false;
    bool ShowHelp = false;
};

struct ParseResult {
    bool Ok = true;
    CliOptions Options{};
    std::string ErrorMessage;
};

[[nodiscard]] ParseResult ParseArgs(std::span<const std::string_view> Args);
[[nodiscard]] std::string GetUsageText();
[[nodiscard]] int RunCli(std::span<const std::string_view> Args, gameplay::IGameModule* GameModule = nullptr);

}  // namespace plana::cli
