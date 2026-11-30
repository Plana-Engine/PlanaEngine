#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string_view>
#include <vector>

#include "plana/cli/CliApp.h"
#include "plana/core/Log.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"

TEST_CASE("Platform Headless synthetic InputFrame injection and button transitions", "[platform][input]") {
    const bool PrevConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    plana::platform::Platform PlatformLayer;
    plana::platform::PlatformConfig Config{};
    Config.Mode = plana::platform::PlatformMode::Headless;
    REQUIRE(PlatformLayer.Initialize(Config));

    plana::platform::InputFrame Frame0{};
    Frame0.SetButtonDown(plana::platform::InputButton::Jump, true);
    Frame0.SetButtonDown(plana::platform::InputButton::MoveForward, true);
    PlatformLayer.InjectInput(Frame0);

    plana::platform::InputFrame Frame1{};
    Frame1.SetButtonDown(plana::platform::InputButton::Jump, true);
    PlatformLayer.InjectInput(Frame1);

    plana::platform::InputFrame Frame2{};
    Frame2.SetButtonDown(plana::platform::InputButton::Jump, false);
    PlatformLayer.InjectInput(Frame2);

    const auto Out0 = PlatformLayer.PollEvents(0, 1.0f / 60.0f);
    REQUIRE(Out0.IsDown(plana::platform::InputButton::Jump));
    REQUIRE(Out0.WasPressed(plana::platform::InputButton::Jump));
    REQUIRE(!Out0.WasReleased(plana::platform::InputButton::Jump));

    const auto Out1 = PlatformLayer.PollEvents(1, 1.0f / 60.0f);
    REQUIRE(Out1.IsDown(plana::platform::InputButton::Jump));
    REQUIRE(!Out1.WasPressed(plana::platform::InputButton::Jump));
    REQUIRE(Out1.WasReleased(plana::platform::InputButton::MoveForward));

    const auto Out2 = PlatformLayer.PollEvents(2, 1.0f / 60.0f);
    REQUIRE(!Out2.IsDown(plana::platform::InputButton::Jump));
    REQUIRE(Out2.WasReleased(plana::platform::InputButton::Jump));

    PlatformLayer.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("Runtime executes explicit 8-stage pipeline deterministically in Headless mode", "[runtime]") {
    const bool PrevConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    using plana::runtime::FrameStage;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.WorkerThreads = 2;
    Config.FixedTimestepSeconds = 1.0 / 60.0;
    Config.MaxFrames = 10;
    Config.DeterministicClock = true;

    REQUIRE(EngineRuntime.Initialize(Config));

    std::vector<FrameStage> RecordedStages;
    std::atomic<plana::u64> ParallelPhysicsWork{0};

    const std::array<FrameStage, 8> AllStages = {
        FrameStage::Input,
        FrameStage::PrePhysics,
        FrameStage::Physics,
        FrameStage::TransformSync,
        FrameStage::PostPhysics,
        FrameStage::Anim,
        FrameStage::RenderSync,
        FrameStage::Render,
    };

    for (FrameStage Stage : AllStages) {
        EngineRuntime.RegisterStageCallback(
            Stage,
            [Stage, &RecordedStages, &ParallelPhysicsWork](
                const plana::runtime::FrameContext& Context,
                plana::core::JobSystem& Jobs,
                plana::core::LinearAllocator& FrameArena
            ) {
                (void)Context;
                RecordedStages.push_back(Stage);

                auto Scratch = FrameArena.AllocateSpan<plana::u64>(64);
                REQUIRE(Scratch.size() == 64);

                if (Stage == FrameStage::Physics) {
                    auto Handle = Jobs.ParallelFor(64, 16, [&](plana::u32) {
                        ParallelPhysicsWork.fetch_add(1, std::memory_order_relaxed);
                    });
                    Jobs.Wait(Handle);
                }
            }
        );
    }

    const auto Stats = EngineRuntime.Run();
    REQUIRE(Stats.FramesExecuted == 10);
    REQUIRE(Stats.SimTicksExecuted == 10);
    REQUIRE(ParallelPhysicsWork.load() == 640);
    REQUIRE(RecordedStages.size() == 80);

    for (plana::usize FrameIdx = 0; FrameIdx < 10; ++FrameIdx) {
        for (plana::usize StageIdx = 0; StageIdx < AllStages.size(); ++StageIdx) {
            REQUIRE(RecordedStages[FrameIdx * 8 + StageIdx] == AllStages[StageIdx]);
        }
    }

    const nlohmann::json Snapshot = EngineRuntime.Inspect();
    REQUIRE(Snapshot["mode"] == "Headless");
    REQUIRE(Snapshot["stats"]["frames_executed"] == 10);
    REQUIRE(Snapshot["stats"]["sim_ticks_executed"] == 10);

    EngineRuntime.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("CLI argument parser and headless execution entry point", "[cli]") {
    const bool PrevConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    const std::array<std::string_view, 7> Args = {
        "--headless",
        "--frames",
        "10",
        "--seed",
        "0xABCD",
        "--threads",
        "2",
    };
    const auto Parsed = plana::cli::ParseArgs(Args);
    REQUIRE(Parsed.Ok);
    REQUIRE(Parsed.Options.Mode == plana::runtime::RuntimeMode::Headless);
    REQUIRE(Parsed.Options.Frames == 10);
    REQUIRE(Parsed.Options.Seed == 0xABCDULL);
    REQUIRE(Parsed.Options.WorkerThreads == 2);

    REQUIRE(plana::cli::RunCli(Args) == 0);

    const std::array<std::string_view, 1> BadArgs = {"--nonexistent-flag"};
    REQUIRE(!plana::cli::ParseArgs(BadArgs).Ok);
    REQUIRE(plana::cli::RunCli(BadArgs) != 0);

    // Order-independent explicit flags when combined with --inspector
    const std::array<std::string_view, 4> HeadlessBeforeInspector = {
        "--headless",
        "--scene",
        "cube",
        "--inspector",
    };
    const auto ParsedInspectorOrder = plana::cli::ParseArgs(HeadlessBeforeInspector);
    REQUIRE(ParsedInspectorOrder.Ok);
    REQUIRE(ParsedInspectorOrder.Options.LaunchInspector);
    REQUIRE(ParsedInspectorOrder.Options.Mode == plana::runtime::RuntimeMode::Headless);
    REQUIRE(!ParsedInspectorOrder.Options.Maximized);
    REQUIRE(ParsedInspectorOrder.Options.DemoScene == plana::render::DemoSceneKind::RotatingCube);
    REQUIRE(ParsedInspectorOrder.Options.SceneFilePath.empty());

    // --inspector defaults to maximized Window mode unless explicit window dimensions are passed
    const std::array<std::string_view, 1> InspectorDefaultArgs = {"--inspector"};
    const auto ParsedInspectorDefault = plana::cli::ParseArgs(InspectorDefaultArgs);
    REQUIRE(ParsedInspectorDefault.Ok);
    REQUIRE(ParsedInspectorDefault.Options.LaunchInspector);
    REQUIRE(ParsedInspectorDefault.Options.Mode == plana::runtime::RuntimeMode::Window);
    REQUIRE(ParsedInspectorDefault.Options.Maximized);

    const std::array<std::string_view, 5> InspectorSizedArgs = {
        "--inspector",
        "--width",
        "1280",
        "--height",
        "720",
    };
    const auto ParsedInspectorSized = plana::cli::ParseArgs(InspectorSizedArgs);
    REQUIRE(ParsedInspectorSized.Ok);
    REQUIRE(ParsedInspectorSized.Options.LaunchInspector);
    REQUIRE(!ParsedInspectorSized.Options.Maximized);

    const std::array<std::string_view, 2> WindowMaximizedArgs = {"--window", "--maximized"};
    const auto ParsedWindowMax = plana::cli::ParseArgs(WindowMaximizedArgs);
    REQUIRE(ParsedWindowMax.Ok);
    REQUIRE(ParsedWindowMax.Options.Mode == plana::runtime::RuntimeMode::Window);
    REQUIRE(ParsedWindowMax.Options.Maximized);

#if defined(PLANA_HEADLESS_ONLY)
    const std::array<std::string_view, 3> WindowArgs = {"--window", "--frames", "1"};
    REQUIRE(plana::cli::RunCli(WindowArgs) != 0);
#else
    plana::runtime::Runtime WindowedRuntime;
    plana::runtime::RuntimeConfig WinConfig{};
    WinConfig.Mode = plana::runtime::RuntimeMode::Window;
    WinConfig.Window.Title = "PlanaEngine Hidden Test";
    WinConfig.Window.Width = 640;
    WinConfig.Window.Height = 360;
    WinConfig.Window.Hidden = true;
    WinConfig.WorkerThreads = 2;
    WinConfig.MaxFrames = 3;

    if (WindowedRuntime.Initialize(WinConfig)) {
        REQUIRE(WindowedRuntime.GetPlatform().GetNativeWindowHandle() != nullptr);
        const auto WinStats = WindowedRuntime.Run();
        REQUIRE(WinStats.FramesExecuted == 3);
        const auto Snapshot = WindowedRuntime.Inspect();
        REQUIRE(Snapshot["mode"] == "Window");
        REQUIRE(Snapshot["platform"]["window_build_supported"] == true);
        WindowedRuntime.Shutdown();
    }
#endif

    plana::core::Logger::SetConsoleEnabled(PrevConsole);
}
