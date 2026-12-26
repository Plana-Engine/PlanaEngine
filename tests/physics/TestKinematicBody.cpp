#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "TestConsoleSilence.h"
#include "TestPhysicsSync.h"
#include "plana/core/JobSystem.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("A kinematic body stops where its Transform stops", "[physics][kinematic]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs, nullptr, {.Gravity = core::Vec3{0.0f, 0.0f, 0.0f}});

    const world::EntityId Platform = SimWorld.Spawn("Platform");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Platform,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 5.0, 0.0}}
    );
    SimWorld.AddOrReplace<physics::RigidBodyComponent>(Platform).MotionKind = physics::BodyMotionKind::Kinematic;
    auto& Collider = SimWorld.AddOrReplace<physics::ColliderComponent>(Platform);
    Collider.Shape = physics::ColliderShapeKind::Sphere;
    Collider.RadiusM = 0.25f;

    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTick = [&]() {
        plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
        plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
        plana::test::SyncPhysicsToWorld(Physics, SimWorld);
    };
    StepTick();

    for (i32 Tick = 1; Tick <= 10; ++Tick) {
        {
            auto Edited = SimWorld.Get<world::TransformComponent>(Platform);
            Edited.Position = core::WorldPosition64{0.1 * static_cast<f64>(Tick), 5.0, 0.0};
            SimWorld.Set(Platform, Edited);
        }
        StepTick();
    }
    for (i32 Tick = 0; Tick < 30; ++Tick) {
        StepTick();
    }

    CHECK(glm::length(Physics.GetLinearVelocity(Platform)) == Catch::Approx(0.0f).margin(1e-4f));
    // The Jolt body is still at the Transform: a ray straight down through it hits its top.
    const physics::RaycastHit Hit = Physics.RaycastClosest(
        physics::RaycastQuery{.Origin = core::WorldPosition64{1.0, 10.0, 0.0}, .MaxDistance = 20.0}
    );
    REQUIRE(Hit.Hit);
    CHECK(Hit.Entity == Platform);
    CHECK(Hit.Position.Y == Catch::Approx(5.25).margin(1e-3));
    CHECK(SimWorld.Get<world::TransformComponent>(Platform).Position.X == Catch::Approx(1.0).margin(1e-6));

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A kinematic body marked as teleported is put there without pushing anything", "[physics][kinematic]") {
    using namespace plana;

    const f64 JumpM = GENERATE(2.0, 50.0);
    CAPTURE(JumpM);
    const test::ScopedConsoleSilence ConsoleSilence;
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs, nullptr);

    const auto SpawnBox = [&](const char* Name,
                              physics::BodyMotionKind MotionKind,
                              core::WorldPosition64 Position,
                              core::Vec3 HalfExtents) {
        const world::EntityId Entity = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(Entity, world::TransformComponent{.Position = Position});
        SimWorld.AddOrReplace<physics::ColliderComponent>(Entity).HalfExtentsM = HalfExtents;
        SimWorld.AddOrReplace<physics::RigidBodyComponent>(Entity).MotionKind = MotionKind;
        return Entity;
    };
    const world::EntityId Platform =
        SpawnBox("Platform", physics::BodyMotionKind::Kinematic, {0.0, 5.0, 0.0}, {1.0f, 0.25f, 1.0f});
    const world::EntityId Crate =
        SpawnBox("Crate", physics::BodyMotionKind::Dynamic, {0.0, 5.5, 0.0}, {0.25f, 0.25f, 0.25f});
    const auto StepTicks = [&](i32 Ticks) {
        for (i32 Tick = 0; Tick < Ticks; ++Tick) {
            test::SyncPhysicsFromWorld(Physics, SimWorld, 1.0 / 60.0);
            test::StepPhysics(Physics, SimWorld, 1.0 / 60.0);
            test::SyncPhysicsToWorld(Physics, SimWorld);
        }
    };
    StepTicks(30);

    auto Edited = SimWorld.Get<world::TransformComponent>(Platform);
    Edited.Position = core::WorldPosition64{JumpM, 5.0, 0.0};
    Edited.MarkTeleported();
    SimWorld.Set(Platform, Edited);
    StepTicks(1);
    CHECK(glm::length(Physics.GetLinearVelocity(Platform)) == Catch::Approx(0.0f).margin(1e-4f));
    CHECK(
        SimWorld.Get<physics::RigidBodyRuntimeComponent>(Crate).LinearVelocityMps.x == Catch::Approx(0.0f).margin(1e-3f)
    );
    const physics::RaycastHit Hit = Physics.RaycastClosest(
        physics::RaycastQuery{.Origin = core::WorldPosition64{JumpM, 10.0, 0.0}, .MaxDistance = 20.0}
    );
    REQUIRE(Hit.Hit);
    CHECK(Hit.Entity == Platform);
    StepTicks(30);
    CHECK(SimWorld.Get<world::TransformComponent>(Crate).Position.Y < 5.0);

    Physics.Shutdown();
    Jobs.Shutdown();
}
