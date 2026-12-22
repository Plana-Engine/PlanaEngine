#include <catch2/catch_test_macros.hpp>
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
    REQUIRE(Physics.Initialize(Jobs));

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

    REQUIRE(SimWorld.Remove<physics::CharacterMoveInputComponent>(Walker));
    StepTicks(60);
    CHECK(SpeedOf() < 0.01f);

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
    REQUIRE(Physics.Initialize(Jobs));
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

    REQUIRE(SimWorld.Remove<physics::CharacterExternalControlComponent>(Walker));
    CHECK(physics::TransformMovedByPhysics(SimWorld, Walker));

    Physics.Shutdown();
    Jobs.Shutdown();
}
