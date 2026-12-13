// Sensors (physics::SensorComponent): a collider that blocks nothing and reports what comes in and goes out.

#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPhysicsSync.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct SensorEvents {
    std::vector<physics::SensorEnteredMessage> Entered;
    std::vector<physics::SensorExitedMessage> Exited;
    // Solid contacts that named the sensor (there should be none).
    i32 SensorContacts = 0;
};

constexpr f64 DeltaSec = 1.0 / 60.0;

void StepTicks(
    physics::PhysicsWorld& Physics,
    world::World& SimWorld,
    world::EntityId Sensor,
    i32 Ticks,
    SensorEvents& Events
) {
    for (i32 Tick = 0; Tick < Ticks; ++Tick) {
        SimWorld.ClearMessages();
        test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
        test::StepPhysics(Physics, SimWorld, DeltaSec);
        test::SyncPhysicsToWorld(Physics, SimWorld);
        for (const physics::SensorEnteredMessage& Entered : SimWorld.ReadMessages<physics::SensorEnteredMessage>()) {
            Events.Entered.push_back(Entered);
        }
        for (const physics::SensorExitedMessage& Exited : SimWorld.ReadMessages<physics::SensorExitedMessage>()) {
            Events.Exited.push_back(Exited);
        }
        for (const physics::CollisionMessage& Contact : SimWorld.ReadMessages<physics::CollisionMessage>()) {
            if (SimWorld.Resolve(Contact.EntityA) == Sensor || SimWorld.Resolve(Contact.EntityB) == Sensor) {
                ++Events.SensorContacts;
            }
        }
    }
}

[[nodiscard]] std::vector<world::EntityId> InsideOf(world::World& SimWorld, world::EntityId Sensor) {
    std::vector<world::EntityId> Inside;
    for (const world::EntityRef& Ref : SimWorld.TryGet<physics::SensorRuntimeComponent>(Sensor)->Inside) {
        Inside.push_back(Ref.Entity);
    }
    return Inside;
}

}  // namespace

TEST_CASE("A sensor reports each body once when it comes in and once when it leaves or is gone", "[physics]") {
    const test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));

    // A floor, a sensor box standing on it (y 0..2), and two crates dropped into the box.
    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = core::WorldPosition64{0.0, -0.5, 0.0};
    SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtents = core::Vec3{20.0f, 0.5f, 20.0f};
    const world::EntityId Sensor = SimWorld.Spawn("Sensor");
    SimWorld.AddOrReplace<world::TransformComponent>(Sensor).Position = core::WorldPosition64{0.0, 1.0, 0.0};
    SimWorld.AddOrReplace<physics::ColliderComponent>(Sensor).HalfExtents = core::Vec3{2.0f, 1.0f, 2.0f};
    SimWorld.AddOrReplace<physics::SensorComponent>(Sensor);
    REQUIRE(SimWorld.TryGet<physics::SensorRuntimeComponent>(Sensor) != nullptr);
    std::vector<world::EntityId> Crates;
    for (const f64 X : {-1.0, 1.0}) {
        const world::EntityId Crate = SimWorld.Spawn("Crate");
        SimWorld.AddOrReplace<world::TransformComponent>(Crate).Position = core::WorldPosition64{X, 4.0, 0.0};
        SimWorld.AddOrReplace<physics::RigidBodyComponent>(Crate).MotionKind = physics::BodyMotionKind::Dynamic;
        SimWorld.AddOrReplace<physics::ColliderComponent>(Crate).HalfExtents = core::Vec3{0.3f, 0.3f, 0.3f};
        Crates.push_back(Crate);
    }
    const core::Uuid FirstCrateId = SimWorld.GetUuid(Crates[0]);

    // They fall through the sensor (it blocks nothing), land on the floor inside it and go to sleep there: each came in
    // once, nothing left, and the static floor is never inside.
    SensorEvents Events;
    StepTicks(Physics, SimWorld, Sensor, 240, Events);
    REQUIRE(Events.Entered.size() == 2u);
    for (const physics::SensorEnteredMessage& Entered : Events.Entered) {
        CHECK(SimWorld.Resolve(Entered.Sensor) == Sensor);
    }
    CHECK(SimWorld.Resolve(Events.Entered[0].Other) == Crates[0]);
    CHECK(SimWorld.Resolve(Events.Entered[1].Other) == Crates[1]);
    CHECK(Events.Exited.empty());
    CHECK(Events.SensorContacts == 0);
    CHECK(InsideOf(SimWorld, Sensor) == Crates);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Crates[0])->Position.Y < 1.0);

    // Moved out of the box: one exit, the other crate stays.
    Events = {};
    SimWorld.SendRequest(
        physics::TeleportRequest{
            .Target = SimWorld.MakeRef(Crates[1]),
            .Position = core::WorldPosition64{10.0, 0.3, 0.0}
        }
    );
    StepTicks(Physics, SimWorld, Sensor, 2, Events);
    CHECK(Events.Entered.empty());
    REQUIRE(Events.Exited.size() == 1u);
    CHECK(SimWorld.Resolve(Events.Exited[0].Other) == Crates[1]);
    CHECK(InsideOf(SimWorld, Sensor) == std::vector<world::EntityId>{Crates[0]});

    // Gone: its exit keeps the Uuid it had, which now resolves to nothing.
    Events = {};
    REQUIRE(SimWorld.Despawn(Crates[0]));
    StepTicks(Physics, SimWorld, Sensor, 1, Events);
    REQUIRE(Events.Exited.size() == 1u);
    CHECK(Events.Exited[0].Other.Id == FirstCrateId);
    CHECK_FALSE(SimWorld.Resolve(Events.Exited[0].Other).IsValid());
    CHECK(InsideOf(SimWorld, Sensor).empty());

    // Without the Sensor the box is solid again, and nothing reports entering it.
    Events = {};
    REQUIRE(SimWorld.Remove<physics::SensorComponent>(Sensor));
    SimWorld.SendRequest(
        physics::TeleportRequest{
            .Target = SimWorld.MakeRef(Crates[1]),
            .Position = core::WorldPosition64{0.0, 4.0, 0.0}
        }
    );
    StepTicks(Physics, SimWorld, Sensor, 120, Events);
    CHECK(Events.Entered.empty());
    CHECK(SimWorld.TryGet<physics::SensorRuntimeComponent>(Sensor) == nullptr);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Crates[1])->Position.Y > 2.0);
}
