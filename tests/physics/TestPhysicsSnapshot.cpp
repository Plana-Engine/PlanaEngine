#include <catch2/catch_test_macros.hpp>
#include <functional>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPhysicsSync.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

constexpr f64 DeltaSec = 1.0 / 60.0;

world::EntityId SpawnBox(world::World& SimWorld, const core::WorldPosition64& Position) {
    const world::EntityId Box = SimWorld.Spawn("Box");
    SimWorld.AddOrReplace<world::TransformComponent>(Box, world::TransformComponent{.Position = Position});
    auto& Body = SimWorld.AddOrReplace<physics::RigidBodyComponent>(Box);
    Body.MotionKind = physics::BodyMotionKind::Dynamic;
    Body.MassKg = 20.0f;
    auto& Collider = SimWorld.AddOrReplace<physics::ColliderComponent>(Box);
    Collider.Shape = physics::ColliderShapeKind::Box;
    Collider.HalfExtentsM = core::Vec3{0.4f, 0.4f, 0.4f};
    return Box;
}

// Every position, rotation and character velocity after each tick, so two runs match only if every tick did.
using Trace = std::vector<f64>;

void Record(const world::World& SimWorld, Trace& Out) {
    for (const world::EntityId Entity : SimWorld.GetAliveEntitiesSorted()) {
        if (const auto* Transform = SimWorld.TryGet<world::TransformComponent>(Entity)) {
            Out.insert(
                Out.end(),
                {Transform->Position.X,
                 Transform->Position.Y,
                 Transform->Position.Z,
                 Transform->Rotation.w,
                 Transform->Rotation.x,
                 Transform->Rotation.y,
                 Transform->Rotation.z}
            );
        }
        if (const auto* Character = SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Entity)) {
            Out.insert(Out.end(), {Character->VelocityMps.x, Character->VelocityMps.y, Character->VelocityMps.z});
        }
    }
}

}  // namespace

TEST_CASE("Ticks after a physics snapshot restore run as they did the first time", "[physics][snapshot]") {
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
    FloorCollider.HalfExtentsM = core::Vec3{30.0f, 0.5f, 30.0f};

    std::vector<world::EntityId> Boxes;
    Boxes.reserve(5);
    for (i32 Index = 0; Index < 5; ++Index) {
        Boxes.push_back(SpawnBox(SimWorld, core::WorldPosition64{0.3 * Index, 0.5 + 0.9 * Index, -3.0}));
    }
    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Walker,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.95, 0.0}}
    );
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);
    SimWorld.AddOrReplace<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, 1.0f};

    const auto Tick = [&] {
        test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
        test::StepPhysics(Physics, SimWorld, DeltaSec);
        test::SyncPhysicsToWorld(Physics, SimWorld);
    };
    for (i32 Index = 0; Index < 45; ++Index) {
        Tick();
    }

    core::Result<world::World::Snapshot> SavedWorld = SimWorld.CaptureSnapshot();
    REQUIRE(SavedWorld);
    core::Result<physics::PhysicsSnapshot> SavedPhysics = Physics.CaptureSnapshot();
    REQUIRE(SavedPhysics);

    const auto PlayOn = [&] {
        Trace Out;
        for (i32 Index = 0; Index < 150; ++Index) {
            if (Index == 10) {
                SpawnBox(SimWorld, core::WorldPosition64{0.0, 3.0, -2.0});
            }
            if (Index == 30) {
                REQUIRE(SimWorld.IsAlive(Boxes[1]));
                SimWorld.Despawn(Boxes[1]);
            }
            if (Index == 50) {
                SimWorld.Get<physics::ColliderComponent>(Boxes[3]).HalfExtentsM = core::Vec3{0.6f, 0.3f, 0.6f};
            }
            if (Index == 70) {
                SimWorld.Get<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{1.0f, 0.0f};
                SimWorld.Get<physics::CharacterMoveInputComponent>(Walker).FacingYawRad = core::Radians{0.5f};
            }
            if (Index == 90) {
                SimWorld.SendRequest(
                    physics::CharacterLaunchRequest{
                        .Target = SimWorld.MakeRef(Walker),
                        .VelocityMps = core::Vec3{0.0f, 5.0f, 0.0f},
                        .KeepHorizontal = true,
                    }
                );
            }
            Tick();
            Record(SimWorld, Out);
        }
        return Out;
    };
    const Trace FirstTime = PlayOn();

    REQUIRE(SimWorld.RestoreSnapshot(*SavedWorld));
    REQUIRE(Physics.RestoreSnapshot(*SavedPhysics));
    const Trace SecondTime = PlayOn();
    CHECK(SecondTime == FirstTime);

    REQUIRE(SimWorld.RestoreSnapshot(*SavedWorld));
    REQUIRE(Physics.RestoreSnapshot(*SavedPhysics));
    CHECK(PlayOn() == FirstTime);

    Physics.Shutdown();
    Jobs.Shutdown();
}
