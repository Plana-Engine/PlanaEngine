#include <catch2/catch_test_macros.hpp>

#include "TestAgentTools.h"
#include "TestRuntimeConfig.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/gameplay/Player.h"
#include "plana/platform/InputFrame.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

using namespace plana;

void AskForPlayers(runtime::Runtime& Engine, u32 Count) {
    REQUIRE(Engine.SendRecordedRequest("LocalPlayersRequest", core::Json{{"count", Count}}));
}

[[nodiscard]] runtime::RuntimeConfig MakeConfig(const char* Name) {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig(Name);
    Config.InitialScenePath = "engine://scenes/default_sandbox.scene.json";
    return Config;
}

[[nodiscard]] u32 CountPlayers(const runtime::Runtime& Engine) {
    u32 Count = 0;
    Engine.GetWorld().Each<gameplay::PlayerComponent>([&](world::EntityId, const gameplay::PlayerComponent&) {
        ++Count;
    });
    return Count;
}

[[nodiscard]] core::Vec2 MoveOf(const runtime::Runtime& Engine, u32 Slot) {
    return Engine.GetWorld().TryGetResource<gameplay::PlayerInputs>()->Slots[Slot].MoveVector;
}

// The gamepads as Platform fills them: player 1 used theirs last.
void InjectSticks(runtime::Runtime& Engine, core::Vec2 Player0, core::Vec2 Player1) {
    platform::InputFrame Frame{};
    Frame.DeltaSec = 1.0f / 60.0f;
    Frame.HasGamepadAnalog = true;
    Frame.RawLeftStick = Player1;
    Frame.PlayerGamepads[0] = platform::GamepadFrame{.Connected = true, .RawLeftStick = Player0};
    Frame.PlayerGamepads[1] = platform::GamepadFrame{.Connected = true, .RawLeftStick = Player1};
    Engine.GetPlatform().InjectInput(Frame);
}

void MoveBySticks(runtime::Runtime& Engine) {
    REQUIRE(Engine.PatchTuning(
        "input_bindings",
        core::Json{{"contexts", {{"Default", {{"move", core::Json::MakeObject()}}}}}}
    ));
}

}  // namespace

TEST_CASE("Each local player moves with their own gamepad", "[runtime][player][gamepad]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig("plana-local-players")));
    MoveBySticks(Engine);
    InjectSticks(Engine, core::Vec2{0.0f, 1.0f}, core::Vec2{1.0f, 0.0f});
    REQUIRE(Engine.StepFrame());
    CHECK(CountPlayers(Engine) == 1u);
    CHECK(MoveOf(Engine, 0).x > 0.9f);
    CHECK(MoveOf(Engine, 1) == core::Vec2{0.0f, 0.0f});

    AskForPlayers(Engine, 2);
    REQUIRE(Engine.StepFrame());
    CHECK(CountPlayers(Engine) == 2u);
    InjectSticks(Engine, core::Vec2{0.0f, 1.0f}, core::Vec2{1.0f, 0.0f});
    REQUIRE(Engine.StepFrame());
    CHECK(MoveOf(Engine, 0).y > 0.9f);
    CHECK(MoveOf(Engine, 0).x == 0.0f);
    CHECK(MoveOf(Engine, 1).x > 0.9f);
    CHECK(MoveOf(Engine, 1).y == 0.0f);

    AskForPlayers(Engine, 1);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CHECK(CountPlayers(Engine) == 1u);
    Engine.Shutdown();
}

TEST_CASE("sim_step holds each local player's gamepad", "[runtime][player][gamepad][agent]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig("plana-local-players-sim-step")));
    REQUIRE(Engine.PatchTuning(
        "input_bindings",
        core::Json{
            {"contexts",
             {{"Default",
               {{"move", core::Json::MakeObject()},
                {"actions", {{"start", {"GamepadStart"}}, {"jump", {"GamepadSouth"}}}}}}}}
        }
    ));
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const auto Step = [&](const core::Json& Input) {
        core::Json Result;
        i32 ErrorCode = 0;
        std::string Error;
        const bool Ok = test::InvokeTool(
            Dispatcher,
            "sim_step",
            {{"frames", 1}, {"inputs", core::Json::MakeArray({Input})}},
            Result,
            ErrorCode,
            Error
        );
        INFO(Error);
        REQUIRE(Ok);
    };
    const auto Down = [&Engine](u32 Slot, core::StringId Action) {
        return Engine.GetWorld().TryGetResource<gameplay::PlayerInputs>()->Slots[Slot].IsActionDown(Action);
    };
    const core::Json Both{
        {"keys", {"GamepadStart"}},
        {"gamepads",
         core::Json::MakeArray({
             core::Json{{"left_stick", {0.0f, 1.0f}}, {"right_stick", {0.0f, 1.0f}}},
             core::Json{{"keys", {"GamepadSouth"}}, {"left_stick", {1.0f, 0.0f}}},
         })},
    };
    Step(Both);
    CHECK(Down(0, "start"_id));
    CHECK(MoveOf(Engine, 0).y > 0.9f);
    CHECK(Engine.GetWorld().TryGetResource<gameplay::PlayerInputs>()->Slots[0].LookDelta.y < 0.0f);  // up

    AskForPlayers(Engine, 2);
    REQUIRE(Engine.StepFrame());
    Step(Both);
    CHECK(Down(0, "start"_id));
    CHECK_FALSE(Down(0, "jump"_id));
    CHECK(MoveOf(Engine, 0).y > 0.9f);
    CHECK_FALSE(Down(1, "start"_id));
    CHECK(Down(1, "jump"_id));
    CHECK(MoveOf(Engine, 1).x > 0.9f);
    Step({{"actions", {"start"}}});
    CHECK(Down(0, "start"_id));
    Engine.Shutdown();
}

TEST_CASE("A replay repeats what every local player did", "[runtime][player][replay]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig("plana-local-players-recorded")));
    MoveBySticks(Engine);
    AskForPlayers(Engine, 2);
    REQUIRE(Engine.StepFrames(2) == 2u);
    for (u32 Frame = 0; Frame < 4; ++Frame) {
        InjectSticks(Engine, core::Vec2{0.0f, 1.0f}, core::Vec2{1.0f, 0.0f});
        REQUIRE(Engine.StepFrame());
    }
    core::Result<core::Json> Recording = Engine.BuildReplay();
    REQUIRE(Recording);

    runtime::Runtime Watcher;
    REQUIRE(Watcher.Initialize(MakeConfig("plana-local-players-watched")));
    REQUIRE(Watcher.StartReplay(*Recording));
    for (u32 Frame = 0; Frame < 100 && Watcher.IsReplayActive(); ++Frame) {
        REQUIRE(Watcher.StepFrame());
    }
    CHECK(Watcher.InspectReplay()["result"]["matches"] == true);
    CHECK(CountPlayers(Watcher) == 2u);
    CHECK(MoveOf(Watcher, 0) == MoveOf(Engine, 0));
    CHECK(MoveOf(Watcher, 1) == MoveOf(Engine, 1));
    CHECK(MoveOf(Watcher, 1).x > 0.9f);
    Watcher.Shutdown();
    Engine.Shutdown();
}
