// A navigation mesh built from the level's colliders (physics::PhysicsWorld::CollectNavigationTriangles).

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
    "Static colliders give the triangles a navigation mesh is built from; a closed door, dynamic bodies and sensors do "
    "not",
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
    (void)SpawnBox("Floor", {0.0, -0.1, 0.0}, {5.0f, 0.1f, 5.0f});
    const world::EntityId Wall = SpawnBox("Wall", {0.0, 0.0, -1.0}, {0.25f, 1.0f, 4.0f});
    SimWorld.Get<physics::ColliderComponent>(Wall).LocalOffset = {0.0f, 1.0f, 0.0f};
    const world::EntityId Ramp = SpawnBox("Ramp", {-4.0, 0.2, -4.0}, {0.5f, 0.5f, 0.5f});
    auto& RampPlace = SimWorld.Get<world::TransformComponent>(Ramp);
    RampPlace.Rotation = core::Quat{0.99254615f, 0.12186934f, 0.0f, 0.0f};
    RampPlace.Scale = core::Vec3{0.46f, 0.2f, 0.58f};
    const world::EntityId Door = SpawnBox("Door", {0.0, 1.0, 4.0}, {0.25f, 1.0f, 1.0f});
    SimWorld.AddOrReplace<physics::RigidBodyComponent>(Door).MotionKind = physics::BodyMotionKind::Kinematic;
    const world::EntityId Crate = SpawnBox("Crate", {-3.0, 0.5, 3.0}, {0.5f, 0.5f, 0.5f});
    SimWorld.AddOrReplace<physics::RigidBodyComponent>(Crate).MotionKind = physics::BodyMotionKind::Dynamic;
    const world::EntityId Zone = SpawnBox("Zone", {3.0, 1.0, 3.0}, {1.0f, 1.0f, 1.0f});
    SimWorld.AddOrReplace<physics::SensorComponent>(Zone);
    test::SyncPhysicsFromWorld(Physics, SimWorld, 1.0 / 60.0);

    const std::vector<core::Vec3> Triangles = Physics.CollectNavigationTriangles();
    REQUIRE(Triangles.size() == plana::usize{108});
    CHECK(std::ranges::all_of(Triangles, [](const core::Vec3& Corner) {
        return std::abs(Corner.x) <= 5.001f && Corner.y >= -0.201f && Corner.y <= 2.001f &&
            std::abs(Corner.z) <= 5.001f;
    }));

    plana::core::Result<ai::NavigationMesh> Mesh = ai::NavigationMesh::Build(Triangles, {});
    REQUIRE(Mesh.has_value());
    const std::vector<core::Vec3> Path = Mesh->FindPath({-3.0f, 0.0f, -3.0f}, {3.0f, 0.0f, -3.0f});
    REQUIRE_FALSE(Path.empty());
    CHECK(std::ranges::any_of(Path, [](const core::Vec3& Corner) {
        return Corner.z > 3.3f;
    }));
}

TEST_CASE(
    "An open door is walked around once it stops, and walked through again once it is closed",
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
    constexpr f64 TickSec = 1.0 / 60.0;

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = {0.0, -0.1, 0.0};
    SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtents = {5.0f, 0.1f, 5.0f};
    const world::EntityId Door = SimWorld.Spawn("Door");
    SimWorld.AddOrReplace<world::TransformComponent>(Door);
    auto& Leaf = SimWorld.AddOrReplace<physics::ColliderComponent>(Door);
    Leaf.HalfExtents = {0.03f, 1.0f, 1.0f};
    Leaf.LocalOffset = {0.0f, 1.0f, 1.0f};
    SimWorld.AddOrReplace<physics::RigidBodyComponent>(Door).MotionKind = physics::BodyMotionKind::Kinematic;
    test::SyncPhysicsFromWorld(Physics, SimWorld, TickSec);

    const auto Walk = [&] {
        const plana::core::Result<ai::NavigationMesh> Mesh =
            ai::NavigationMesh::Build(Physics.CollectNavigationTriangles(), {});
        REQUIRE(Mesh.has_value());
        return Mesh->FindPath({-3.0f, 0.0f, 0.0f}, {3.0f, 0.0f, 0.0f});
    };
    const auto Straight = [](const std::vector<core::Vec3>& Path) {
        return Path.size() == 2u;
    };
    const u64 ClosedVersion = Physics.GetNavigationGeometryVersion();
    CHECK(Physics.CollectNavigationTriangles().size() == plana::usize{36});
    CHECK(Straight(Walk()));

    SimWorld.Get<world::TransformComponent>(Door).Rotation = glm::angleAxis(glm::radians(90.0f), core::Axis::Up);
    test::SyncPhysicsFromWorld(Physics, SimWorld, TickSec);
    CHECK(Physics.GetNavigationGeometryVersion() == ClosedVersion);
    CHECK(Physics.CollectNavigationTriangles().size() == plana::usize{36});
    test::SyncPhysicsFromWorld(Physics, SimWorld, TickSec);
    const u64 OpenVersion = Physics.GetNavigationGeometryVersion();
    CHECK(OpenVersion != ClosedVersion);
    CHECK(Physics.CollectNavigationTriangles().size() == plana::usize{72});
    const std::vector<core::Vec3> AroundLeaf = Walk();
    REQUIRE_FALSE(AroundLeaf.empty());
    CHECK_FALSE(Straight(AroundLeaf));
    test::SyncPhysicsFromWorld(Physics, SimWorld, TickSec);
    CHECK(Physics.GetNavigationGeometryVersion() == OpenVersion);

    SimWorld.Get<world::TransformComponent>(Door).Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    test::SyncPhysicsFromWorld(Physics, SimWorld, TickSec);
    CHECK(Physics.GetNavigationGeometryVersion() != OpenVersion);
    test::SyncPhysicsFromWorld(Physics, SimWorld, TickSec);
    CHECK(Physics.CollectNavigationTriangles().size() == plana::usize{36});
    CHECK(Straight(Walk()));
}
