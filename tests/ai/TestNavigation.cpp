// Navigation agents in a running Runtime: ai.build_navmesh builds the level's mesh once from its static colliders and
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

void SpawnLevel(world::World& World, f64 WallEndZ) {
    const auto SpawnBox = [&](const char* Name, core::WorldPosition64 Position, core::Vec3 HalfExtents) {
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity).Position = Position;
        World.AddOrReplace<physics::ColliderComponent>(Entity).HalfExtents = HalfExtents;
    };
    SpawnBox("Floor", {0.0, -0.1, 0.0}, {6.0f, 0.1f, 6.0f});
    World.AddOrReplace<ai::NavigationSurfaceComponent>(World.Spawn("NavigationSurface"));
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

TEST_CASE(
    "Explicit navigation updates publish on the next build tick and cannot outlive a scene",
    "[ai][navmesh][runtime]"
) {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 3.0);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const auto* Service = World.TryGetResource<ai::NavigationService>();
    REQUIRE(Service != nullptr);
    REQUIRE(Service->GetMesh() != nullptr);
    const u64 Version = Service->GetMeshVersion();
    const core::Vec3 From{-3.0f, 0.0f, -3.0f};
    const core::Vec3 To{3.0f, 0.0f, -3.0f};
    const world::EntityId Block = World.Spawn("Block");
    World.AddOrReplace<world::TransformComponent>(Block).Position = {0.0, 1.0, 4.5};
    World.AddOrReplace<physics::ColliderComponent>(Block).HalfExtents = {0.25f, 1.0f, 1.5f};
    World.SendRequest(ai::NavigationRebuildRequest{});
    World.SendRequest(ai::NavigationRebuildRequest{});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Service->GetMeshVersion() == Version);
    REQUIRE(Service->GetMesh() != nullptr);
    CHECK_FALSE(Service->GetMesh()->FindPath(From, To).empty());
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(Service->GetMesh() != nullptr);
    CHECK(Service->GetMeshVersion() == Version + 1);
    CHECK(Service->GetMesh()->FindPath(From, To).empty());
    CHECK(Service->GetMesh()->GetRebuiltTileCount() == 2u);
    World.SendRequest(ai::NavigationRebuildRequest{});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(Service->GetMeshVersion() == Version + 1);
    World.SendRequest(ai::NavigationRebuildRequest{});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    Engine.ClearWorldScene("new-level");
    SpawnLevel(World, 3.0);
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    REQUIRE(Service->GetMesh() != nullptr);
    CHECK_FALSE(Service->GetMesh()->FindPath(From, To).empty());
    Engine.Shutdown();
}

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
        FarthestZ = std::max(FarthestZ, World.Get<world::TransformComponent>(Walker).Position.Z);
    }
    CHECK(AgentState(World, Walker).Status == ai::NavigationAgentStatus::Arrived);
    const core::WorldPosition64 End = World.Get<world::TransformComponent>(Walker).Position;
    CHECK(std::abs(End.X - 3.0) < 0.5);
    CHECK(std::abs(End.Z + 3.0) < 0.5);
    CHECK(FarthestZ > 3.0);
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Walker).MoveInput == core::Vec2{0.0f, 0.0f});

    World.SendRequest(ai::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {-3.0, 0.0, -3.0}});
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(AgentState(World, Walker).Status == ai::NavigationAgentStatus::Moving);
    World.SendRequest(ai::NavigationStopRequest{.Agent = World.MakeRef(Walker)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(AgentState(World, Walker).Status == ai::NavigationAgentStatus::Idle);
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Walker).MoveInput == core::Vec2{0.0f, 0.0f});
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
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Walker).MoveInput == core::Vec2{0.0f, 0.0f});
    CHECK(World.Get<world::TransformComponent>(Walker).Position.X < -2.5);
    Engine.Shutdown();
}

TEST_CASE("The navigation service builds a mesh once and forgets it on reset", "[ai][navmesh]") {
    const test::ScopedConsoleSilence Quiet;
    ai::NavigationService Navigation;
    CHECK_FALSE(Navigation.IsBuilt());
    CHECK(Navigation.GetMesh() == nullptr);
    CHECK(Navigation.GetMeshVersion() == 0u);
    Navigation.Build({});
    CHECK(Navigation.IsBuilt());
    CHECK(Navigation.GetMesh() == nullptr);
    const std::vector<core::Vec3> Floor{
        {-4.0f, 0.0f, -4.0f},
        {-4.0f, 0.0f, 4.0f},
        {4.0f, 0.0f, 4.0f},
        {-4.0f, 0.0f, -4.0f},
        {4.0f, 0.0f, 4.0f},
        {4.0f, 0.0f, -4.0f},
    };
    Navigation.Reset();
    CHECK_FALSE(Navigation.IsBuilt());
    Navigation.Build(Floor);
    CHECK(Navigation.IsBuilt());
    REQUIRE(Navigation.GetMesh() != nullptr);
    const u64 BuiltVersion = Navigation.GetMeshVersion();
    Navigation.Reset();
    CHECK(Navigation.GetMesh() == nullptr);
    CHECK(Navigation.GetMeshVersion() > BuiltVersion);
}

TEST_CASE(
    "The scene's navigation mesh is built once: opening a door keeps it, replacing the scene builds a new one",
    "[ai][navmesh][runtime]"
) {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    const auto* Service = World.TryGetResource<ai::NavigationService>();
    REQUIRE(Service != nullptr);
    const ai::NavigationService& Navigation = *Service;
    SpawnLevel(World, 3.0);
    const world::EntityId Door = World.Spawn("Door");
    World.AddOrReplace<world::TransformComponent>(Door).Position = {3.0, 0.0, 0.0};
    World.AddOrReplace<physics::ColliderComponent>(Door).HalfExtents = {0.03f, 1.0f, 1.0f};
    World.AddOrReplace<physics::RigidBodyComponent>(Door).MotionKind = physics::BodyMotionKind::Kinematic;
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(Navigation.GetMesh() != nullptr);
    const u64 BuiltVersion = Navigation.GetMeshVersion();

    World.Get<world::TransformComponent>(Door).Rotation = glm::angleAxis(glm::radians(90.0f), core::Axis::Up);
    const world::EntityId Crate = World.Spawn("Crate");
    World.AddOrReplace<world::TransformComponent>(Crate).Position = {-3.0, 0.5, 3.0};
    World.AddOrReplace<physics::ColliderComponent>(Crate).HalfExtents = {0.5f, 0.5f, 0.5f};
    REQUIRE(Engine.StepFrames(5) == 5ULL);
    CHECK(Navigation.GetMeshVersion() == BuiltVersion);

    Engine.ClearWorldScene("navigation-next");
    CHECK(Navigation.GetMesh() == nullptr);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Navigation.GetMesh() == nullptr);
    SpawnLevel(World, 3.0);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Navigation.GetMesh() != nullptr);
    CHECK(Navigation.GetMeshVersion() > BuiltVersion);
    Engine.Shutdown();
}
