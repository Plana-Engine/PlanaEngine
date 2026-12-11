#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestPhysicsSync.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("SidesOf gives each entity of a contact its own side, the normal pointing away from it", "[physics]") {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));

    // A crate dropped on a floor: whichever of the two physics calls EntityA, the crate's side points down into the
    // floor and the floor's side up into the crate.
    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = core::WorldPosition64{0.0, -0.5, 0.0};
    SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtents = core::Vec3{5.0f, 0.5f, 5.0f};
    const world::EntityId Crate = SimWorld.Spawn("Crate");
    SimWorld.AddOrReplace<world::TransformComponent>(Crate).Position = core::WorldPosition64{0.0, 2.0, 0.0};
    SimWorld.AddOrReplace<physics::RigidBodyComponent>(Crate).MotionKind = physics::BodyMotionKind::Dynamic;
    SimWorld.AddOrReplace<physics::ColliderComponent>(Crate);

    physics::CollisionMessage Landing{};
    bool Landed = false;
    constexpr f64 DeltaSec = 1.0 / 60.0;
    for (i32 Tick = 0; Tick < 120 && !Landed; ++Tick) {
        SimWorld.ClearMessages(plana::world::WaitingMessages::Deliver);
        test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
        test::StepPhysics(Physics, SimWorld, DeltaSec);
        test::SyncPhysicsToWorld(Physics, SimWorld);
        for (const physics::CollisionMessage& Contact : SimWorld.ReadMessages<physics::CollisionMessage>()) {
            Landing = Contact;
            Landed = true;
        }
    }
    REQUIRE(Landed);

    i32 CrateSides = 0;
    i32 FloorSides = 0;
    for (const physics::ContactSide& Side : physics::SidesOf(SimWorld, Landing)) {
        if (Side.Mine == Crate) {
            ++CrateSides;
            CHECK(Side.Other == Floor);
            CHECK(Side.NormalToOther.y == Catch::Approx(-1.0f).margin(0.01f));
        } else {
            ++FloorSides;
            CHECK(Side.Mine == Floor);
            CHECK(Side.Other == Crate);
            CHECK(Side.NormalToOther.y == Catch::Approx(1.0f).margin(0.01f));
        }
    }
    CHECK(CrateSides == 1);
    CHECK(FloorSides == 1);
}
