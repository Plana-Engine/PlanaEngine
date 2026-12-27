#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <concepts>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "AnimationWriteKey.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestLogLevels.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestSystem.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/cli/CliApp.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

TEST_CASE("CLI headless execution entry point", "[runtime][cli]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::array<std::string_view, 4> Args = {"--frames", "10", "--seed", "0xABCD"};
    REQUIRE(plana::cli::RunCli(Args) == 0);

    const plana::test::ScopedLogLevels LogLevels;
    const std::array<std::string_view, 4> RunWithLogLevel = {"--log-level", "warn", "--log-level", "Physics=error"};
    REQUIRE(plana::cli::RunCli(RunWithLogLevel) == 0);
    CHECK(plana::core::Logger::GetMinLevel(plana::core::LogCategory::Render) == plana::core::LogLevel::Warn);
    CHECK(plana::core::Logger::GetMinLevel(plana::core::LogCategory::Physics) == plana::core::LogLevel::Error);

    const std::array<std::string_view, 1> BadArgs = {"--nonexistent-flag"};
    REQUIRE(plana::cli::RunCli(BadArgs) == 2);
    const std::array<std::string_view, 1> HelpArgs = {"--help"};
    REQUIRE(plana::cli::RunCli(HelpArgs) == 0);

#if defined(PLANA_HEADLESS_ONLY)
    const std::array<std::string_view, 3> WindowArgs = {"--window", "--frames", "1"};
    REQUIRE(plana::cli::RunCli(WindowArgs) != 0);
#else
    plana::runtime::Runtime WindowedRuntime;
    plana::runtime::RuntimeConfig WinConfig{};
    WinConfig.Mode = plana::runtime::RuntimeMode::Window;
    WinConfig.Graphics = plana::runtime::GraphicsMode::Off;
    WinConfig.Window.Title = "PlanaEngine Hidden Test";
    WinConfig.Window.Width = 640;
    WinConfig.Window.Height = 360;
    WinConfig.Window.Hidden = true;
    WinConfig.WorkerThreads = 2;
    WinConfig.MaxFrames = 3;

    REQUIRE(WindowedRuntime.Initialize(WinConfig));
    REQUIRE(WindowedRuntime.GetPlatform().GetNativeWindowHandle() != nullptr);
    const plana::runtime::RuntimeStats WinStats = plana::test::ValueOf(WindowedRuntime.Run());
    REQUIRE(WinStats.FramesExecuted == 3);
    const auto Snapshot = WindowedRuntime.Inspect();
    REQUIRE(Snapshot["Mode"] == "Window");
    REQUIRE(Snapshot["Platform"]["WindowBuildSupported"] == true);
    WindowedRuntime.Shutdown();
#endif
}

namespace {

// Longer than a busy machine holds up a frame by itself, so that only a frame or stage with this stall takes this long.
constexpr std::chrono::milliseconds StallTime{500};
constexpr double StallMs = std::chrono::duration<double, std::milli>(StallTime).count();

plana::runtime::RuntimeStats RunWithStalledFirstFrame(plana::u64 WarmupFrames, plana::core::Json& OutSnapshot) {
    using plana::world::SystemStage;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.WorkerThreads = 1;
    Config.MaxFrames = 6;
    Config.TimingWarmupFrames = WarmupFrames;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));

    plana::u64 Runs = 0;
    const plana::test::ScopedTestSystem Stall(
        EngineRuntime,
        {
            .Name = "test.stall",
            .Stage = SystemStage::PrePhysics,
            .Run = [&Runs](plana::world::SystemContext&) {
                if (Runs++ == 0) {
                    std::this_thread::sleep_for(StallTime);
                }
            },
        }
    );

    const plana::runtime::RuntimeStats Stats = plana::test::ValueOf(EngineRuntime.Run());
    OutSnapshot = EngineRuntime.CapturePerformanceSnapshot();
    EngineRuntime.Shutdown();
    return Stats;
}

}  // namespace

TEST_CASE("CLI --warmup-frames extends a bounded run", "[runtime][cli][perf]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::array<std::string_view, 4> Args = {"--frames", "4", "--warmup-frames", "2"};
    REQUIRE(plana::cli::RunCli(Args) == 0);
}

namespace {

[[nodiscard]] plana::u64 CountHotReloadsAfterEdit(
    std::optional<plana::u32> PollIntervalMs,
    const char* Stem,
    bool FullReload = false
) {
    const std::filesystem::path TemporaryContent = plana::test::MakeUniqueTemporaryPath(Stem);
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::create_directories(TemporaryContent / "tuning", Ec);
    std::ofstream(TemporaryContent / "tuning" / "spring_bone.json") << R"({"SchemaVersion":1,"Values":{}})";

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = TemporaryContent.generic_string();
    Config.EnableHotReload = true;
    Config.HotReloadPollIntervalMs = PollIntervalMs;
    REQUIRE(Engine.Initialize(Config));

    REQUIRE(Engine.GetVfs().WriteTextAtomic(
        "engine://tuning/spring_bone.json",
        R"({"SchemaVersion":1,"Values":{"ReferenceRateHz":20.0}})"
    ));
    if (FullReload) {
        Engine.RequestFullReload();
    }
    REQUIRE(Engine.StepFrame());
    const plana::u64 Applied = Engine.GetStats().HotReloadEventsApplied;

    Engine.Shutdown();
    std::filesystem::remove_all(TemporaryContent, Ec);
    return Applied;
}

}  // namespace
