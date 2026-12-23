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

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeConfig(u32 TickHz, f32 GravityMps2 = 9.81f) {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-tick-rate-test");
    Config.Project.FixedTickHz = TickHz;
    Config.Project.GravityMps2 = GravityMps2;
    return Config;
}

[[nodiscard]] f64 DropAfterOneSecond(runtime::Runtime& Engine, u32 TickHz) {
    world::World& World = Engine.GetWorld();
    const world::EntityId Ball = World.Spawn("FallingBall");
    World.AddOrReplace<world::TransformComponent>(
        Ball,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 100.0, 0.0}}
    );
    auto& Body = World.AddOrReplace<physics::RigidBodyComponent>(Ball);
    Body.LinearDampingPerSec = 0.0f;
    Body.AllowSleeping = false;
    World.AddOrReplace<physics::ColliderComponent>(Ball).Shape = physics::ColliderShapeKind::Sphere;
    REQUIRE(Engine.StepFrames(TickHz) == TickHz);
    return 100.0 - World.Get<world::TransformComponent>(Ball).Position.Y;
}

}  // namespace

TEST_CASE("Simulated seconds give the same results at 30, 60 and 120 ticks a second", "[runtime][tick_rate]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    for (const u32 TickHz : {30u, 60u, 120u}) {
        INFO("tick rate " << TickHz << " Hz");
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeConfig(TickHz)));
        Engine.ClearWorldScene("empty");

        const u64 TwoSecTicks = 2ULL * TickHz;
        REQUIRE(Engine.StepFrames(TwoSecTicks) == TwoSecTicks);
        CHECK(Engine.GetStats().SimTicksExecuted == TwoSecTicks);
        const auto* const Time = Engine.GetWorld().TryGetResource<world::FixedTime>();
        REQUIRE(Time != nullptr);
        CHECK(Time->StepSec == 1.0 / static_cast<f64>(TickHz));
        const auto* const Clock = Engine.GetWorld().TryGetResource<world::AudioClock>();
        REQUIRE(Clock != nullptr);
        CHECK(Clock->Frames == 96000u);
        CHECK(Engine.Inspect()["fixed_tick_hz"] == TickHz);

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

    const core::Json Physics = Engine.GetPhysicsWorld().Inspect(Engine.GetWorld());
    CHECK(Physics["max_bodies"] == 2048u);
    CHECK(Physics["max_contacts"] == 1024u);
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
