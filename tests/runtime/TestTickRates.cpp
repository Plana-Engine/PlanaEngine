#include <catch2/catch_test_macros.hpp>
#include <string>

#include "TestConsoleSilence.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

// The fixed tick rate is a project setting (runtime::GameProjectConfig::FixedTickHz). The same simulated seconds give
// the same results at 30, 60 and 120 ticks a second: a hidden 60 Hz assumption shows up here as a rate that drifts.
// Headless, no GPU.

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeConfig(u32 TickHz, f32 GravityMps2 = 9.81f) {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-tick-rate-test");
    Config.Project.FixedTickHz = TickHz;
    Config.Project.GravityMps2 = GravityMps2;
    return Config;
}

// Height a free sphere dropped from 100 m has fallen after one simulated second.
[[nodiscard]] f64 DropAfterOneSecond(runtime::Runtime& Engine, u32 TickHz) {
    world::World& World = Engine.GetWorld();
    const world::EntityId Ball = World.Spawn("FallingBall");
    World.AddOrReplace<world::TransformComponent>(Ball).Position = core::WorldPosition64{0.0, 100.0, 0.0};
    auto& Body = World.AddOrReplace<physics::RigidBodyComponent>(Ball);
    Body.LinearDamping = 0.0f;
    Body.AllowSleeping = false;
    World.AddOrReplace<physics::ColliderComponent>(Ball).Shape = physics::ColliderShapeKind::Sphere;
    REQUIRE(Engine.StepFrames(TickHz) == TickHz);
    return 100.0 - World.TryGet<world::TransformComponent>(Ball)->Position.Y;
}

}  // namespace

TEST_CASE("Simulated seconds give the same results at 30, 60 and 120 ticks a second", "[runtime][tick_rate]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    for (const u32 TickHz : {30u, 60u, 120u}) {
        INFO("tick rate " << TickHz << " Hz");
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeConfig(TickHz)));
        Engine.ClearWorldScene("empty");

        // One frame is one tick of 1 / TickHz s on the deterministic clock.
        const u64 TwoSecondsTicks = 2ULL * TickHz;
        REQUIRE(Engine.StepFrames(TwoSecondsTicks) == TwoSecondsTicks);
        CHECK(Engine.GetStats().SimTicksExecuted == TwoSecondsTicks);
        const auto* const Time = Engine.GetWorld().TryGetResource<world::FixedTime>();
        REQUIRE(Time != nullptr);
        CHECK(Time->StepSec == 1.0 / static_cast<f64>(TickHz));
        // Two seconds of audio, exactly, whatever the tick length.
        const auto* const Clock = Engine.GetWorld().TryGetResource<world::AudioClock>();
        REQUIRE(Clock != nullptr);
        CHECK(Clock->Frames == 96000u);
        CHECK(Engine.Inspect()["fixed_tick_hz"] == TickHz);

        // Free fall over one second: 4.9 m, within what the step size changes (semi-implicit Euler).
        const f64 DropM = DropAfterOneSecond(Engine, TickHz);
        CHECK(DropM > 4.6);
        CHECK(DropM < 5.3);
    }
}

TEST_CASE("Project gravity and physics capacities reach the physics world", "[runtime][tick_rate][physics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config = MakeConfig(60u, 1.62f);
    Config.Project.MaxPhysicsBodies = 2048u;
    Config.Project.MaxContacts = 1024u;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("empty");

    const core::Json Physics = Engine.GetPhysicsWorld().Inspect();
    CHECK(Physics["max_bodies"] == 2048u);
    CHECK(Physics["max_contacts"] == 1024u);
    // Moon gravity: 0.81 m in the first second.
    const f64 DropM = DropAfterOneSecond(Engine, 60u);
    CHECK(DropM > 0.7);
    CHECK(DropM < 0.9);
}

TEST_CASE("A tick rate outside 10..240 Hz does not start", "[runtime][tick_rate]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Slow;
    CHECK_FALSE(Slow.Initialize(MakeConfig(5u)));
    runtime::Runtime Fast;
    CHECK_FALSE(Fast.Initialize(MakeConfig(500u)));
}

TEST_CASE("A replay recorded at another tick rate is refused", "[runtime][tick_rate][replay]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Recorder;
    REQUIRE(Recorder.Initialize(MakeConfig(30u)));
    // The runtime records every tick since the scene started.
    Recorder.ClearWorldScene("empty");
    REQUIRE(Recorder.StepFrames(10) == 10u);
    core::Result<core::Json> Recording = Recorder.BuildInputRecording();
    REQUIRE(Recording);
    CHECK((*Recording)["fixed_timestep_sec"] == 1.0 / 30.0);

    runtime::Runtime Player;
    REQUIRE(Player.Initialize(MakeConfig(60u)));
    Player.ClearWorldScene("empty");
    const std::string Refusal = test::FailureMessage(Player.StartReplay(*Recording, -1.0));
    CHECK(Refusal.find("recorded at 30 ticks a second, this game runs 60") != std::string::npos);
}
