// A navigation mesh built from the level's static colliders (physics::PhysicsWorld::CollectStaticTriangles).

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPhysicsSync.h"
#include "plana/ai/NavigationMesh.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE(
    "Static colliders give the triangles a navigation mesh is built from; moving bodies and sensors do not",
    "[ai][navmesh][physics]"
) {
    using namespace plana;
    const test::ScopedConsoleSilence Quiet;
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));

    const auto SpawnBox = [&](const char* Name, core::WorldPosition64 Position, core::Vec3 HalfExtents) {
        const world::EntityId Entity = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(Entity).Position = Position;
        SimWorld.AddOrReplace<physics::ColliderComponent>(Entity).HalfExtents = HalfExtents;
        return Entity;
    };
    // A 10 x 10 m floor whose top is at y = 0 and a wall across it with a gap at its far end.
    (void)SpawnBox("Floor", {0.0, -0.1, 0.0}, {5.0f, 0.1f, 5.0f});
    // The wall's entity stands on the floor and its box is lifted by the collider's offset (a shape around a shape).
    const world::EntityId Wall = SpawnBox("Wall", {0.0, 0.0, -1.0}, {0.25f, 1.0f, 4.0f});
    SimWorld.TryGet<physics::ColliderComponent>(Wall)->LocalOffset = {0.0f, 1.0f, 0.0f};
    // A tilted, scaled block (a ramp) in a corner.
    const world::EntityId Ramp = SpawnBox("Ramp", {-4.0, 0.2, -4.0}, {0.5f, 0.5f, 0.5f});
    auto& RampPlace = *SimWorld.TryGet<world::TransformComponent>(Ramp);
    RampPlace.Rotation = core::Quat{0.99254615f, 0.12186934f, 0.0f, 0.0f};
    RampPlace.Scale = core::Vec3{0.46f, 0.2f, 0.58f};
    // A door in the gap moves (kinematic), a crate falls (dynamic) and a trigger zone is a sensor: none of them is
    // part of the level a walker plans around.
    const world::EntityId Door = SpawnBox("Door", {0.0, 1.0, 4.0}, {0.25f, 1.0f, 1.0f});
    SimWorld.AddOrReplace<physics::RigidBodyComponent>(Door).MotionKind = physics::BodyMotionKind::Kinematic;
    const world::EntityId Crate = SpawnBox("Crate", {-3.0, 0.5, 3.0}, {0.5f, 0.5f, 0.5f});
    SimWorld.AddOrReplace<physics::RigidBodyComponent>(Crate).MotionKind = physics::BodyMotionKind::Dynamic;
    const world::EntityId Zone = SpawnBox("Zone", {3.0, 1.0, 3.0}, {1.0f, 1.0f, 1.0f});
    SimWorld.AddOrReplace<physics::SensorComponent>(Zone);
    test::SyncPhysicsFromWorld(Physics, SimWorld, 1.0 / 60.0);

    const std::vector<core::Vec3> Triangles = Physics.CollectStaticTriangles();
    // Three boxes, 12 triangles each.
    REQUIRE(Triangles.size() == plana::usize{108});
    CHECK(std::ranges::all_of(Triangles, [](const core::Vec3& Corner) {
        return std::abs(Corner.x) <= 5.001f && Corner.y >= -0.201f && Corner.y <= 2.001f &&
            std::abs(Corner.z) <= 5.001f;
    }));

    plana::core::Result<ai::NavigationMesh> Mesh = ai::NavigationMesh::Build(Triangles, {});
    REQUIRE(Mesh.has_value());
    // The path goes through the door's gap: the door is not part of the mesh.
    const std::vector<core::Vec3> Path = Mesh->FindPath({-3.0f, 0.0f, -3.0f}, {3.0f, 0.0f, -3.0f});
    REQUIRE_FALSE(Path.empty());
    CHECK(std::ranges::any_of(Path, [](const core::Vec3& Corner) {
        return Corner.z > 3.3f;
    }));
}
