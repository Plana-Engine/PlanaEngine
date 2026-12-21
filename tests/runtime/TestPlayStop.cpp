// Play and Stop (ARCHITECTURE 3.7, Edit/Play split): Stop puts back the world play began in, keeping every unsaved
// scene edit, those made while playing included.

#include <catch2/catch_test_macros.hpp>
#include <string>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "ThirdPersonSampleSession.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"

namespace {

using namespace plana;

void PlayFrames(runtime::Runtime& Engine, u64 Count) {
    for (u64 Index = 0; Index < Count; ++Index) {
        platform::InputFrame Frame{};
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;
        Frame.SetKeyDown(platform::KeyCode::KeyW, true);
        Frame.MoveAxis = core::Vec2{0.3f, 0.0f};
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrames(1) == 1u);
    }
}

core::Json Invoke(agent::AgentDispatcher& Dispatcher, const std::string& Tool, const core::Json& Params) {
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    const bool Ok = test::InvokeTool(Dispatcher, Tool, Params, Result, ErrorCode, Error);
    INFO(Tool << " -> " << Error);
    REQUIRE(Ok);
    return Result;
}

void TintCrate(runtime::Runtime& Engine, agent::AgentDispatcher& Dispatcher, core::Vec4 Tint) {
    (void)Invoke(
        Dispatcher,
        "entity_patch",
        {{"uuid", test::UuidOfNamed(Engine.GetWorld(), "Crate1")},
         {"components", {{"MaterialOverride", {{"tint_color", {Tint.x, Tint.y, Tint.z, Tint.w}}}}}}}
    );
}

[[nodiscard]] core::Vec4 CrateTint(const runtime::Runtime& Engine) {
    const world::World& World = Engine.GetWorld();
    const auto* const Override = World.TryGet<world::MaterialOverrideComponent>(World.FindEntityByName("Crate1"));
    return Override != nullptr ? Override->TintColor : core::Vec4{1.0f, 1.0f, 1.0f, 1.0f};
}

[[nodiscard]] core::WorldPosition64 PlayerPosition(const runtime::Runtime& Engine) {
    const world::World& World = Engine.GetWorld();
    const auto* const Transform = World.TryGet<world::TransformComponent>(World.FindEntityByName("PlayerMannequin"));
    REQUIRE(Transform != nullptr);
    return Transform->Position;
}

}  // namespace

TEST_CASE(
    "Stop puts the world back as it was at Play, and the edits made before Play are still unsaved",
    "[runtime][agent][play_stop][slow]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");

    // Editing: paused ticks move no game time, so play has not started and Stop has nothing to put back.
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CHECK_FALSE(Engine.HasPlayStarted());
    CHECK(Invoke(Dispatcher, "sim_stop", core::Json::MakeObject())["stopped"] == false);

    const core::Vec4 EditedTint{0.8f, 0.4f, 0.2f, 1.0f};
    TintCrate(Engine, Dispatcher, EditedTint);
    REQUIRE(Engine.StepFrames(2) == 2u);
    const std::string HashBeforePlay = Engine.ComputeSimulationStateHash();
    const core::Json EditsBeforePlay = Engine.GetSceneEdits().ToJson();
    const core::WorldPosition64 PlayerBeforePlay = PlayerPosition(Engine);
    REQUIRE_FALSE(Engine.GetSceneEdits().IsEmpty());

    Engine.SetSimulationPaused(false);
    PlayFrames(Engine, 90);
    CHECK(Engine.HasPlayStarted());
    CHECK(Engine.ComputeSimulationStateHash() != HashBeforePlay);
    CHECK(PlayerPosition(Engine) != PlayerBeforePlay);

    const core::Json Stopped = Invoke(Dispatcher, "sim_stop", core::Json::MakeObject());
    CHECK(Stopped["stopped"] == true);
    CHECK(Engine.IsSimulationPaused());
    CHECK_FALSE(Engine.HasPlayStarted());
    CHECK(Engine.GetRewindTimeline().LengthSec == 0.0);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CHECK(Engine.ComputeSimulationStateHash() == HashBeforePlay);
    CHECK(PlayerPosition(Engine) == PlayerBeforePlay);
    CHECK(CrateTint(Engine) == EditedTint);
    CHECK(Engine.GetSceneEdits().ToJson() == EditsBeforePlay);
}

TEST_CASE("Stop keeps the edits made while playing and drops what the game changed", "[runtime][agent][play_stop]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");

    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(2) == 2u);
    const core::WorldPosition64 PlayerBeforePlay = PlayerPosition(Engine);
    REQUIRE(Engine.GetSceneEdits().IsEmpty());

    Engine.SetSimulationPaused(false);
    PlayFrames(Engine, 30);
    const core::Vec4 PlayTint{0.1f, 0.7f, 0.3f, 1.0f};
    TintCrate(Engine, Dispatcher, PlayTint);
    const core::Json Spawned = Invoke(Dispatcher, "entity_spawn", {{"name", "PlacedWhilePlaying"}});
    PlayFrames(Engine, 30);
    // A rewind inside the play changes nothing about where Stop goes back to.
    (void)Invoke(Dispatcher, "sim_rewind", {{"time_sec", 0.1}});

    CHECK(Invoke(Dispatcher, "sim_stop", core::Json::MakeObject())["stopped"] == true);
    REQUIRE(Engine.StepFrames(2) == 2u);
    CHECK(PlayerPosition(Engine) == PlayerBeforePlay);
    CHECK(CrateTint(Engine) == PlayTint);
    CHECK(Engine.GetWorld().FindEntityByName("PlacedWhilePlaying").IsValid());
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 2u);
    (void)Spawned;
}
