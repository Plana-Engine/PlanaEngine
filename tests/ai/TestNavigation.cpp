// Navigation agents in a running Runtime: ai.update_navmesh builds the level's mesh from its static colliders and
// ai.follow_paths walks characters along it.

#include <algorithm>
#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/ai/Navigation.h"
#include "plana/core/Math.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

// A 12 x 12 m floor whose top is at y = 0 and a 2 m wall along x = 0 from z = -6 to WallEndZ.
void SpawnLevel(world::World& World, f64 WallEndZ) {
    const auto SpawnBox = [&](const char* Name, core::WorldPosition64 Position, core::Vec3 HalfExtents) {
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity).Position = Position;
        World.AddOrReplace<physics::ColliderComponent>(Entity).HalfExtents = HalfExtents;
    };
    SpawnBox("Floor", {0.0, -0.1, 0.0}, {6.0f, 0.1f, 6.0f});
    const f64 WallCenterZ = (-6.0 + WallEndZ) / 2.0;
    SpawnBox("Wall", {0.0, 1.0, WallCenterZ}, {0.25f, 1.0f, static_cast<f32>((WallEndZ + 6.0) / 2.0)});
}

world::EntityId SpawnWalker(world::World& World, core::WorldPosition64 Position) {
    const world::EntityId Walker = World.Spawn("Walker");
    World.AddOrReplace<world::TransformComponent>(Walker).Position = Position;
    World.AddOrReplace<physics::CharacterControllerComponent>(Walker);
    World.AddOrReplace<physics::CharacterMoveInputComponent>(Walker).MoveSpeedMps = 4.0f;
    World.AddOrReplace<ai::NavigationAgentComponent>(Walker);
    return Walker;
}

const ai::NavigationAgentRuntimeComponent& AgentState(const world::World& World, world::EntityId Walker) {
    const auto* Agent = World.TryGet<ai::NavigationAgentRuntimeComponent>(Walker);
    REQUIRE(Agent != nullptr);
    return *Agent;
}

}  // namespace

TEST_CASE("A navigation agent walks its character around a wall to where it was sent", "[ai][navmesh][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 3.0);
    const world::EntityId Walker = SpawnWalker(World, {-3.0, 0.05, -3.0});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(AgentState(World, Walker).Status == ai::NavigationAgentStatus::Idle);

    World.SendRequest(ai::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {3.0, 0.0, -3.0}});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(AgentState(World, Walker).Status == ai::NavigationAgentStatus::Moving);
    f64 FarthestZ = -6.0;
    for (i32 Tick = 0; Tick < 360 && AgentState(World, Walker).Status == ai::NavigationAgentStatus::Moving; ++Tick) {
        REQUIRE(Engine.StepFrames(1) == 1ULL);
        FarthestZ = std::max(FarthestZ, World.TryGet<world::TransformComponent>(Walker)->Position.Z);
    }
    CHECK(AgentState(World, Walker).Status == ai::NavigationAgentStatus::Arrived);
    const core::WorldPosition64 End = World.TryGet<world::TransformComponent>(Walker)->Position;
    CHECK(std::abs(End.X - 3.0) < 0.5);
    CHECK(std::abs(End.Z + 3.0) < 0.5);
    // It went through the gap past the wall's end at z = 3, and stands still there.
    CHECK(FarthestZ > 3.0);
    CHECK(World.TryGet<physics::CharacterMoveInputComponent>(Walker)->MoveInput == core::Vec2{0.0f, 0.0f});

    // Sent back and stopped on the way: it stays where it stopped.
    World.SendRequest(ai::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {-3.0, 0.0, -3.0}});
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(AgentState(World, Walker).Status == ai::NavigationAgentStatus::Moving);
    World.SendRequest(ai::NavigationStopRequest{.Agent = World.MakeRef(Walker)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(AgentState(World, Walker).Status == ai::NavigationAgentStatus::Idle);
    CHECK(World.TryGet<physics::CharacterMoveInputComponent>(Walker)->MoveInput == core::Vec2{0.0f, 0.0f});
    Engine.Shutdown();
}

TEST_CASE("A navigation agent sent where it cannot reach stops at once", "[ai][navmesh][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 6.0);
    const world::EntityId Walker = SpawnWalker(World, {-3.0, 0.05, -3.0});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    World.SendRequest(ai::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {3.0, 0.0, -3.0}});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(AgentState(World, Walker).Status == ai::NavigationAgentStatus::Unreachable);
    CHECK(World.TryGet<physics::CharacterMoveInputComponent>(Walker)->MoveInput == core::Vec2{0.0f, 0.0f});
    CHECK(World.TryGet<world::TransformComponent>(Walker)->Position.X < -2.5);
    Engine.Shutdown();
}

TEST_CASE("The navigation mesh is rebuilt only when the static colliders change", "[ai][navmesh]") {
    ai::NavigationService Navigation;
    CHECK(Navigation.GetMesh() == nullptr);
    CHECK(Navigation.GetMeshVersion() == 0u);
    // No level yet: built, with no mesh.
    CHECK(Navigation.Update(0, {}));
    CHECK(Navigation.GetMesh() == nullptr);
    CHECK_FALSE(Navigation.Update(0, {}));
    // A floor: two triangles facing up.
    const std::vector<core::Vec3> Floor{
        {-4.0f, 0.0f, -4.0f},
        {-4.0f, 0.0f, 4.0f},
        {4.0f, 0.0f, 4.0f},
        {-4.0f, 0.0f, -4.0f},
        {4.0f, 0.0f, 4.0f},
        {4.0f, 0.0f, -4.0f},
    };
    CHECK(Navigation.Update(1, Floor));
    REQUIRE(Navigation.GetMesh() != nullptr);
    CHECK(Navigation.GetMeshVersion() == 2u);
    CHECK_FALSE(Navigation.Update(1, Floor));
    CHECK(Navigation.GetMeshVersion() == 2u);
}
