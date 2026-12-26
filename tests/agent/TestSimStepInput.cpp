// An agent plays the game with input of its own, beside the person's devices, until the person stops it.

#include <catch2/catch_test_macros.hpp>
#include <string>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"

using namespace plana;
using platform::KeyCode;

TEST_CASE("Injected game input plays in place of the devices and lets go of its keys at the end", "[input][agent]") {
    platform::Platform Window;
    REQUIRE(Window.Initialize({.Mode = platform::PlatformMode::Headless}));
    platform::InputFrame Forward{};
    Forward.SetKeyDown(KeyCode::KeyW, true);
    Window.InjectGameInput(Forward);
    platform::InputFrame Jump{};
    Jump.SetKeyDown(KeyCode::Space, true);
    Window.InjectInput(Jump);

    const platform::InputFrame Devices = Window.PollEvents(7u, 0.1f);
    CHECK(Devices.IsKeyDown(KeyCode::Space));
    CHECK_FALSE(Devices.IsKeyDown(KeyCode::KeyW));
    const platform::InputFrame Played = Window.TakeGameInput(Devices);
    CHECK(Played.ForGame);
    CHECK(Played.Tick == 7u);
    CHECK(Played.WasKeyPressed(KeyCode::KeyW));
    CHECK_FALSE(Played.IsKeyDown(KeyCode::Space));

    const platform::InputFrame After = Window.TakeGameInput(Window.PollEvents(8u, 0.1f));
    CHECK_FALSE(After.ForGame);
    CHECK(After.WasKeyReleased(KeyCode::KeyW));
    CHECK_FALSE(Window.TakeGameInput(Window.PollEvents(9u, 0.1f)).WasKeyReleased(KeyCode::KeyW));
    Window.Shutdown();
}

TEST_CASE("The person stops a long sim_step, and the next one runs", "[agent][sim_step]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sim-step-stop")));
    Engine.SetSimulationPaused(true);
    agent::EditorCommandRegistry Commands(Engine);
    const agent::EditSource Agent = agent::EditSource::Agent("chat");
    const u64 Hook =
        Engine.RegisterFrameHook(runtime::FrameHookPoint::BeforeTicks, [&](const runtime::FrameContext& Frame) {
            if (Frame.FrameIndex == 3u) {
                Commands.StopRunningCommand();
            }
        });
    const core::Result<core::Json> Stopped = Commands.Invoke("sim_step", {{"frames", 1000}}, Agent);
    REQUIRE_FALSE(Stopped.has_value());
    CHECK(Stopped.error().Message.contains("stopped"));
    CHECK(Engine.GetStats().FramesExecuted < 10u);
    CHECK(Engine.GetPendingSimulationSteps() == 0u);

    const core::Result<core::Json> Next = Commands.Invoke("sim_step", {{"frames", 5}}, Agent);
    REQUIRE(Next.has_value());
    CHECK((*Next)["frames_executed"] == 5);
    Engine.UnregisterFrameHook(Hook);
    Engine.Shutdown();
}
