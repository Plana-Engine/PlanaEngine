#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <string>

#include "TestConsoleSilence.h"
#include "TestPhysicsSync.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("A character moves only while a CharacterMoveInput asks it to", "[physics][character]") {
    using namespace plana;

    const test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Floor,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, -0.5, 0.0}}
    );
    auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
    FloorCollider.Shape = physics::ColliderShapeKind::Box;
    FloorCollider.HalfExtentsM = core::Vec3{200.0f, 0.5f, 200.0f};
    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Walker,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.95, 0.0}}
    );
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTicks = [&](i32 Ticks) {
        for (i32 Tick = 0; Tick < Ticks; ++Tick) {
            plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
            plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
            plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        }
    };
    const auto SpeedOf = [&] {
        return SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker).HorizontalSpeedMps;
    };

    StepTicks(60);
    REQUIRE(SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker).IsGrounded);
    CHECK(SpeedOf() < 0.01f);

    auto& MoveIntent = SimWorld.AddOrReplace<physics::CharacterMoveInputComponent>(Walker);
    MoveIntent.MoveInput = core::Vec2{0.0f, 1.0f};
    MoveIntent.MoveSpeedMps = 2.0f;
    StepTicks(60);
    CHECK(SpeedOf() > 1.9f);
    CHECK(SimWorld.Get<world::TransformComponent>(Walker).Position.Z < -1.0);

    SimWorld.Remove<physics::CharacterMoveInputComponent>(Walker);
    StepTicks(60);
    CHECK(SpeedOf() < 0.01f);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A jump rises along the same arc at every tick rate", "[physics][character]") {
    using namespace plana;

    const test::ScopedConsoleSilence ConsoleSilence;
    const i32 TicksPerSec = GENERATE(30, 60, 120);
    CAPTURE(TicksPerSec);

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Floor,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, -0.5, 0.0}}
    );
    SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtentsM = core::Vec3{5.0f, 0.5f, 5.0f};
    const world::EntityId Jumper = SimWorld.Spawn("Jumper");
    SimWorld.AddOrReplace<world::TransformComponent>(Jumper);
    auto& Controller = SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Jumper);
    Controller.JumpVelocityMps = 5.0f;
    Controller.JumpTakeoffDelaySec = 0.0f;
    Controller.GravityScale = 1.0f;

    const f64 DeltaSec = 1.0 / TicksPerSec;
    const auto StepTicks = [&](i32 Ticks) {
        for (i32 Tick = 0; Tick < Ticks; ++Tick) {
            test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
            test::StepPhysics(Physics, SimWorld, DeltaSec);
            test::SyncPhysicsToWorld(Physics, SimWorld);
        }
    };
    const auto HeightM = [&] {
        return SimWorld.Get<world::TransformComponent>(Jumper).Position.Y;
    };
    StepTicks(TicksPerSec);
    const f64 GroundM = HeightM();

    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Jumper)});
    StepTicks(TicksPerSec / 2);
    const f64 GravityMps2 = physics::PhysicsWorldConfig{}.Gravity.y;
    CHECK(HeightM() - GroundM == Catch::Approx(5.0 * 0.5 + 0.5 * GravityMps2 * 0.5 * 0.5).margin(0.005));

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE(
    "CharacterMoveInput and CharacterExternalControl need a CharacterController; external control holds physics off",
    "[physics][character]"
) {
    using namespace plana;

    const test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    const core::Json IntentOnly{
        {"Transform", core::Json::MakeObject()},
        {"CharacterMoveInput", core::Json::MakeObject()}
    };
    CHECK(
        SimWorld.FindComponentRuleErrors(world::EntityId{}, IntentOnly)
            .find("CharacterMoveInput needs CharacterController") != std::string::npos
    );
    const core::Json ExternalOnly{
        {"Transform", core::Json::MakeObject()},
        {"CharacterExternalControl", core::Json::MakeObject()},
    };
    CHECK(
        SimWorld.FindComponentRuleErrors(world::EntityId{}, ExternalOnly)
            .find("CharacterExternalControl needs CharacterController") != std::string::npos
    );

    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);
    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(Walker);
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);
    SimWorld.AddOrReplace<physics::CharacterExternalControlComponent>(Walker);
    SimWorld.AddOrReplace<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, 1.0f};
    SimWorld.GetOrAdd<physics::CharacterControllerRuntimeComponent>(physics::PhysicsWrite, Walker).VelocityMps =
        core::Vec3{0.0f, 0.0f, -4.0f};
    CHECK_FALSE(physics::TransformMovedByPhysics(SimWorld, Walker));

    for (i32 Tick = 0; Tick < 10; ++Tick) {
        {
            auto Edited = SimWorld.Get<world::TransformComponent>(Walker);
            Edited.Position = core::WorldPosition64{3.0, 2.0, 1.0};
            SimWorld.Set(Walker, Edited);
        }
        plana::test::SyncPhysicsFromWorld(Physics, SimWorld, 1.0 / 60.0);
        plana::test::StepPhysics(Physics, SimWorld, 1.0 / 60.0);
        plana::test::SyncPhysicsToWorld(Physics, SimWorld);
    }
    CHECK(
        SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker).State ==
        physics::CharacterMovementState::ExternalControl
    );
    CHECK(SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker).VelocityMps == core::Vec3{0.0f});
    const core::WorldPosition64 Position = SimWorld.Get<world::TransformComponent>(Walker).Position;
    CHECK(Position.X == 3.0);
    CHECK(Position.Y == 2.0);

    SimWorld.Remove<physics::CharacterExternalControlComponent>(Walker);
    CHECK(physics::TransformMovedByPhysics(SimWorld, Walker));

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE(
    "A character held by a wall reports the speed it moves at, not the speed it asked for",
    "[physics][character]"
) {
    using namespace plana;

    const test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const auto SpawnBox = [&](const char* Name, core::WorldPosition64 Center, core::Vec3 HalfExtents) {
        const world::EntityId Entity = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(Entity, world::TransformComponent{.Position = Center});
        SimWorld.AddOrReplace<physics::ColliderComponent>(Entity).HalfExtentsM = HalfExtents;
    };
    SpawnBox("Floor", {0.0, -0.5, 0.0}, {50.0f, 0.5f, 50.0f});
    SpawnBox("Wall", {0.0, 1.5, -2.1}, {5.0f, 1.5f, 0.1f});
    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(Walker, world::TransformComponent{.Position = {0.0, 0.05, 0.0}});
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTick = [&] {
        plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
        plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
        plana::test::SyncPhysicsToWorld(Physics, SimWorld);
    };
    const auto RunOf = [&]() -> const physics::CharacterControllerRuntimeComponent& {
        return SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker);
    };
    for (i32 Tick = 0; Tick < 20; ++Tick) {
        StepTick();
    }
    REQUIRE(RunOf().IsGrounded);

    auto& MoveIntent = SimWorld.AddOrReplace<physics::CharacterMoveInputComponent>(Walker);
    MoveIntent.MoveInput = core::Vec2{0.0f, 1.0f};
    MoveIntent.MoveSpeedMps = 4.5f;
    for (i32 Tick = 0; Tick < 120; ++Tick) {
        StepTick();
    }
    const core::WorldPosition64 Before = SimWorld.Get<world::TransformComponent>(Walker).Position;
    for (i32 Tick = 0; Tick < 30; ++Tick) {
        StepTick();
    }
    REQUIRE(SimWorld.Get<world::TransformComponent>(Walker).Position.DistanceTo(Before) < 0.01);
    CHECK(RunOf().HorizontalSpeedMps < 0.1f);
    CHECK(glm::length(core::Vec2{RunOf().VelocityMps.x, RunOf().VelocityMps.z}) < 0.1f);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A character that keeps crouch held stays crouched all the way down stairs", "[physics][character]") {
    using namespace plana;

    const test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const auto SpawnBox = [&](const char* Name, core::WorldPosition64 Center, core::Vec3 HalfExtents) {
        const world::EntityId Entity = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(Entity, world::TransformComponent{.Position = Center});
        SimWorld.AddOrReplace<physics::ColliderComponent>(Entity).HalfExtentsM = HalfExtents;
    };
    SpawnBox("Floor", {0.0, -0.5, 0.0}, {50.0f, 0.5f, 50.0f});
    // The stairs of the Third Person Sample: 0.2 m high, 0.45 m deep, down toward -Z.
    constexpr i32 Steps = 6;
    constexpr f32 StepHeightM = 0.2f;
    constexpr f32 StepDepthM = 0.45f;
    SpawnBox("Landing", {0.0, 0.6, 1.5}, {1.5f, 0.6f, 1.5f});
    for (i32 Step = 0; Step < Steps; ++Step) {
        const f32 HalfHeightM = StepHeightM * static_cast<f32>(Steps - Step) * 0.5f;
        SpawnBox(
            "Stair",
            {0.0, static_cast<f64>(HalfHeightM), -static_cast<f64>(StepDepthM) * (Step + 0.5)},
            {1.5f, HalfHeightM, StepDepthM * 0.5f}
        );
    }
    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(Walker, world::TransformComponent{.Position = {0.0, 1.25, 1.0}});
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTick = [&] {
        plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
        plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
        plana::test::SyncPhysicsToWorld(Physics, SimWorld);
    };
    const auto RunOf = [&]() -> const physics::CharacterControllerRuntimeComponent& {
        return SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker);
    };
    for (i32 Tick = 0; Tick < 20; ++Tick) {
        StepTick();
    }
    REQUIRE(RunOf().IsGrounded);

    auto& MoveIntent = SimWorld.AddOrReplace<physics::CharacterMoveInputComponent>(Walker);
    MoveIntent.Crouch = true;
    StepTick();
    REQUIRE(RunOf().UsingCrouchShape);
    SimWorld.Get<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, 1.0f};
    i32 TicksStanding = 0;
    for (i32 Tick = 0; Tick < 240; ++Tick) {
        StepTick();
        TicksStanding += RunOf().UsingCrouchShape ? 0 : 1;
    }
    REQUIRE(SimWorld.Get<world::TransformComponent>(Walker).Position.Y < 0.05);
    CHECK(TicksStanding == 0);

    Physics.Shutdown();
    Jobs.Shutdown();
}
