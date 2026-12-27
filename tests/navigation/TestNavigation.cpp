#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestRecordedLog.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/navigation/Navigation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

void SpawnLevel(world::World& World, f64 WallEndZ) {
    const auto SpawnBox = [&](const char* Name, core::WorldPosition64 Position, core::Vec3 HalfExtents) {
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity, world::TransformComponent{.Position = Position});
        World.AddOrReplace<physics::ColliderComponent>(Entity).HalfExtentsM = HalfExtents;
    };
    SpawnBox("Floor", {0.0, -0.1, 0.0}, {6.0f, 0.1f, 6.0f});
    World.AddOrReplace<navigation::NavigationSurfaceComponent>(World.Spawn("NavigationSurface"));
    const f64 WallCenterZ = (-6.0 + WallEndZ) / 2.0;
    SpawnBox("Wall", {0.0, 1.0, WallCenterZ}, {0.25f, 1.0f, static_cast<f32>((WallEndZ + 6.0) / 2.0)});
}

world::EntityId SpawnWalker(world::World& World, core::WorldPosition64 Position) {
    const world::EntityId Walker = World.Spawn("Walker");
    World.AddOrReplace<world::TransformComponent>(Walker, world::TransformComponent{.Position = Position});
    World.AddOrReplace<physics::CharacterControllerComponent>(Walker);
    World.AddOrReplace<physics::CharacterMoveInputComponent>(Walker).MoveSpeedMps = 4.0f;
    World.AddOrReplace<navigation::NavigationAgentComponent>(Walker);
    return Walker;
}

const navigation::NavigationAgentRuntimeComponent& AgentState(const world::World& World, world::EntityId Walker) {
    const auto* Agent = World.TryGet<navigation::NavigationAgentRuntimeComponent>(Walker);
    REQUIRE(Agent != nullptr);
    return *Agent;
}

}  // namespace

TEST_CASE("Navigation registers its systems and data without AI", "[navigation][navmesh]") {
    world::World World;
    world::SystemScheduler Systems;
    navigation::RegisterNavigationTypes(World);
    REQUIRE(navigation::AddNavigationSystems(Systems).has_value());
    CHECK(Systems.HasSystem("navigation.build_navmesh"));
    CHECK(Systems.HasSystem("navigation.follow_paths"));
    CHECK(World.HasResource<navigation::NavigationState>());
    REQUIRE(World.SendRequestJson("NavigationRebuildRequest", core::Json::MakeObject()).has_value());
    CHECK(World.TakeRequests<navigation::NavigationRebuildRequest>().size() == 1u);
    const world::EntityId Walker = World.Spawn("Walker");
    World.AddOrReplace<navigation::NavigationAgentComponent>(Walker);
    CHECK(World.Has<navigation::NavigationAgentRuntimeComponent>(Walker));
}

TEST_CASE(
    "Explicit navigation updates publish on the next build tick and cannot outlive a scene",
    "[navigation][navmesh][runtime]"
) {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 3.0);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const auto* Service = World.TryGetResource<navigation::NavigationState>();
    REQUIRE(Service != nullptr);
    REQUIRE(Service->TryGetMesh() != nullptr);
    const u64 Version = Service->GetMeshVersion();
    const core::Vec3 From{-3.0f, 0.0f, -3.0f};
    const core::Vec3 To{3.0f, 0.0f, -3.0f};
    const world::EntityId Block = World.Spawn("Block");
    World.AddOrReplace<world::TransformComponent>(Block, world::TransformComponent{.Position = {0.0, 1.0, 4.5}});
    World.AddOrReplace<physics::ColliderComponent>(Block).HalfExtentsM = {0.25f, 1.0f, 1.5f};
    World.SendRequest(navigation::NavigationRebuildRequest{});
    World.SendRequest(navigation::NavigationRebuildRequest{});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Service->GetMeshVersion() == Version);
    REQUIRE(Service->TryGetMesh() != nullptr);
    CHECK_FALSE(Service->TryGetMesh()->FindPath(From, To).empty());
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(Service->TryGetMesh() != nullptr);
    CHECK(Service->GetMeshVersion() == Version + 1);
    CHECK(Service->TryGetMesh()->FindPath(From, To).empty());
    CHECK(Service->TryGetMesh()->GetRebuiltTileCount() == 2u);
    World.SendRequest(navigation::NavigationRebuildRequest{});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(Service->GetMeshVersion() == Version + 1);
    World.SendRequest(navigation::NavigationRebuildRequest{});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    Engine.ClearWorldScene("new-level");
    SpawnLevel(World, 3.0);
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    REQUIRE(Service->TryGetMesh() != nullptr);
    CHECK_FALSE(Service->TryGetMesh()->FindPath(From, To).empty());
    Engine.Shutdown();
}

TEST_CASE(
    "A navigation agent walks its character around a wall to where it was sent",
    "[navigation][navmesh][runtime]"
) {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 3.0);
    const world::EntityId Walker = SpawnWalker(World, {-3.0, 0.05, -3.0});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Idle);

    World.SendRequest(
        navigation::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {3.0, 0.0, -3.0}}
    );
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Moving);
    f64 FarthestZ = -6.0;
    for (i32 Tick = 0; Tick < 360 && AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Moving;
         ++Tick) {
        REQUIRE(Engine.StepFrames(1) == 1ULL);
        FarthestZ = std::max(FarthestZ, World.Get<world::TransformComponent>(Walker).Position.Z);
    }
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Arrived);
    const core::WorldPosition64 End = World.Get<world::TransformComponent>(Walker).Position;
    CHECK(std::abs(End.X - 3.0) < 0.5);
    CHECK(std::abs(End.Z + 3.0) < 0.5);
    CHECK(FarthestZ > 3.0);
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Walker).MoveInput == core::Vec2{0.0f, 0.0f});

    World.SendRequest(
        navigation::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {-3.0, 0.0, -3.0}}
    );
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Moving);
    World.SendRequest(navigation::NavigationStopRequest{.Agent = World.MakeRef(Walker)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Idle);
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Walker).MoveInput == core::Vec2{0.0f, 0.0f});
    Engine.Shutdown();
}

TEST_CASE("Paths follow the walls that were moved before the play", "[navigation][navmesh][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 3.0);
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    const auto FindCornerCount = [&World] {
        const auto* const Navigation = std::as_const(World).TryGetResource<navigation::NavigationState>();
        REQUIRE(Navigation->TryGetMesh() != nullptr);
        const auto Local = [Navigation](core::WorldPosition64 Place) {
            return core::Vec3{Place.OffsetFrom(Navigation->GetOrigin())};
        };
        return Navigation->TryGetMesh()->FindPath(Local({-3.0, 0.0, -3.0}), Local({3.0, 0.0, -3.0})).size();
    };
    REQUIRE(FindCornerCount() > 2u);

    const world::EntityId Wall = World.FindEntityByName("Wall");
    REQUIRE(Engine.EditEntityComponents(
        Wall,
        {{"Transform", {{"Position", {0.0, 50.0, 0.0}}}}},
        core::FieldFilter::Editable
    ));
    const std::array<std::string, 1> Moved = {"Position"};
    Engine.GetSceneEdits().RecordFields(World, Wall, "Transform", Moved);
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(FindCornerCount() == 2u);
    Engine.Shutdown();
}

TEST_CASE("A long arrival distance does not cut the corners on the way", "[navigation][navmesh][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 3.0);
    const world::EntityId Walker = SpawnWalker(World, {-3.0, 0.05, -3.0});
    World.Get<navigation::NavigationAgentComponent>(Walker).ArriveDistanceM = 3.0f;
    World.SendRequest(
        navigation::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {3.0, 0.0, -3.0}}
    );
    REQUIRE(Engine.StepFrames(360) == 360ULL);
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Arrived);
    const core::WorldPosition64 End = World.Get<world::TransformComponent>(Walker).Position;
    CHECK(std::hypot(End.X - 3.0, End.Z + 3.0) < 3.1);
    Engine.Shutdown();
}

TEST_CASE("A navigation agent sent where it cannot reach stops at once", "[navigation][navmesh][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 6.0);
    const world::EntityId Walker = SpawnWalker(World, {-3.0, 0.05, -3.0});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    World.SendRequest(
        navigation::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {3.0, 0.0, -3.0}}
    );
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Unreachable);
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Walker).MoveInput == core::Vec2{0.0f, 0.0f});
    CHECK(World.Get<world::TransformComponent>(Walker).Position.X < -2.5);
    Engine.Shutdown();
}

TEST_CASE(
    "A navigation agent in a scene without a navigation mesh is told it cannot get there",
    "[navigation][runtime]"
) {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Walker = SpawnWalker(World, {0.0, 0.05, 0.0});
    World.SendRequest(
        navigation::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {3.0, 0.0, 0.0}}
    );
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Unreachable);
    Engine.Shutdown();
}

TEST_CASE("A navigation agent sent off before the first build waits for the mesh", "[navigation][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 3.0);
    const world::EntityId Walker = SpawnWalker(World, {-3.0, 0.05, -3.0});
    World.SendRequest(
        navigation::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {3.0, 0.0, -3.0}}
    );
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Moving);
    CHECK_FALSE(AgentState(World, Walker).Corners.empty());
    Engine.Shutdown();
}

TEST_CASE("The navigation service builds a mesh once and forgets it on reset", "[navigation][navmesh]") {
    const test::ScopedConsoleSilence Quiet;
    navigation::NavigationState Navigation;
    CHECK_FALSE(Navigation.IsBuilt());
    CHECK(Navigation.TryGetMesh() == nullptr);
    CHECK(Navigation.GetMeshVersion() == 0u);
    Navigation.Build({}, {});
    CHECK(Navigation.IsBuilt());
    CHECK(Navigation.TryGetMesh() == nullptr);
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
    Navigation.Build({}, Floor);
    CHECK(Navigation.IsBuilt());
    REQUIRE(Navigation.TryGetMesh() != nullptr);
    const u64 BuiltVersion = Navigation.GetMeshVersion();
    Navigation.Reset();
    CHECK(Navigation.TryGetMesh() == nullptr);
    CHECK(Navigation.GetMeshVersion() > BuiltVersion);
}

TEST_CASE(
    "The scene's navigation mesh is built once: opening a door keeps it, replacing the scene builds a new one",
    "[navigation][navmesh][runtime]"
) {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    const auto* Service = World.TryGetResource<navigation::NavigationState>();
    REQUIRE(Service != nullptr);
    const navigation::NavigationState& Navigation = *Service;
    SpawnLevel(World, 3.0);
    const world::EntityId Door = World.Spawn("Door");
    World.AddOrReplace<world::TransformComponent>(Door, world::TransformComponent{.Position = {3.0, 0.0, 0.0}});
    World.AddOrReplace<physics::ColliderComponent>(Door).HalfExtentsM = {0.03f, 1.0f, 1.0f};
    World.AddOrReplace<physics::RigidBodyComponent>(Door).MotionKind = physics::BodyMotionKind::Kinematic;
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(Navigation.TryGetMesh() != nullptr);
    const u64 BuiltVersion = Navigation.GetMeshVersion();

    {
        auto Edited = World.Get<world::TransformComponent>(Door);
        Edited.Rotation = glm::angleAxis(glm::radians(90.0f), core::Axis::Up);
        World.Set(Door, Edited);
    }
    const world::EntityId Crate = World.Spawn("Crate");
    World.AddOrReplace<world::TransformComponent>(Crate, world::TransformComponent{.Position = {-3.0, 0.5, 3.0}});
    World.AddOrReplace<physics::ColliderComponent>(Crate).HalfExtentsM = {0.5f, 0.5f, 0.5f};
    REQUIRE(Engine.StepFrames(5) == 5ULL);
    CHECK(Navigation.GetMeshVersion() == BuiltVersion);

    Engine.ClearWorldScene("navigation-next");
    CHECK(Navigation.TryGetMesh() == nullptr);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Navigation.TryGetMesh() == nullptr);
    SpawnLevel(World, 3.0);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Navigation.TryGetMesh() != nullptr);
    CHECK(Navigation.GetMeshVersion() > BuiltVersion);
    Engine.Shutdown();
}

TEST_CASE("Moving a navigation obstacle changes routes only on affected ticks", "[navigation][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-obstacle")));
    auto& World = Engine.GetWorld();
    SpawnLevel(World, 3.0);
    const auto Box = World.Spawn("Obstacle");
    World.AddOrReplace<world::TransformComponent>(Box, world::TransformComponent{.Position = {0.0, 1.0, 4.5}});
    World.AddOrReplace<navigation::NavigationObstacleComponent>(Box).HalfExtentsM = {0.25f, 1.0f, 1.6f};
    REQUIRE(Engine.StepFrames(1) == 1u);
    const auto* Service = World.TryGetResource<navigation::NavigationState>();
    REQUIRE(Service);
    REQUIRE(Service->TryGetMesh());
    const core::Vec3 From{-3.0f, 0.0f, -3.0f};
    const core::Vec3 To{3.0f, 0.0f, -3.0f};
    CHECK(Service->TryGetMesh()->FindPath(From, To).empty());
    const u64 Version = Service->GetMeshVersion();
    REQUIRE(Engine.StepFrames(2) == 2u);
    CHECK(Service->GetMeshVersion() == Version);
    {
        auto Edited = World.Get<world::TransformComponent>(Box);
        Edited.Position = {20.0, 1.0, 4.5};
        World.Set(Box, Edited);
    }
    REQUIRE(Engine.StepFrames(1) == 1u);
    CHECK(Service->GetMeshVersion() == Version + 1);
    REQUIRE(Service->TryGetMesh());
    CHECK_FALSE(Service->TryGetMesh()->FindPath(From, To).empty());
}

TEST_CASE("A navigation agent that cannot get past a locked door says so", "[navigation][navmesh][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 3.0);
    // Fills the only gap. It can move, so the navigation mesh leads through it.
    const world::EntityId Door = World.Spawn("Door");
    World.AddOrReplace<world::TransformComponent>(Door, world::TransformComponent{.Position = {0.0, 1.0, 4.5}});
    World.AddOrReplace<physics::ColliderComponent>(Door).HalfExtentsM = {0.1f, 1.0f, 1.5f};
    World.AddOrReplace<physics::RigidBodyComponent>(Door).MotionKind = physics::BodyMotionKind::Kinematic;
    const world::EntityId Walker = SpawnWalker(World, {-3.0, 0.05, 3.0});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    World.SendRequest(
        navigation::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {3.0, 0.0, 3.0}}
    );
    REQUIRE(Engine.StepFrames(60) == 60ULL);
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Moving);
    REQUIRE(Engine.StepFrames(180) == 180ULL);
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Unreachable);
    CHECK(World.Get<physics::CharacterMoveInputComponent>(Walker).MoveInput == core::Vec2{0.0f, 0.0f});
    CHECK(World.Get<world::TransformComponent>(Walker).Position.X < 0.0);
    Engine.Shutdown();
}

TEST_CASE("A navigation agent that could not get there goes on once the way opens", "[navigation][navmesh][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 6.0);
    const world::EntityId Walker = SpawnWalker(World, {-3.0, 0.05, -3.0});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    World.SendRequest(
        navigation::NavigationMoveRequest{.Agent = World.MakeRef(Walker), .Destination = {3.0, 0.0, -3.0}}
    );
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    REQUIRE(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Unreachable);

    World.Despawn(World.FindEntityByName("Wall"));
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    World.SendRequest(navigation::NavigationRebuildRequest{});
    REQUIRE(Engine.StepFrames(180) == 180ULL);
    CHECK(AgentState(World, Walker).Status == navigation::NavigationAgentStatus::Arrived);
    Engine.Shutdown();
}

TEST_CASE("An agent larger than the navigation mesh is made for is named once", "[navigation][navmesh][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-navigation-test")));
    world::World& World = Engine.GetWorld();
    SpawnLevel(World, 3.0);
    const world::EntityId Walker = SpawnWalker(World, {-3.0, 0.05, -3.0});
    const world::EntityId Giant = SpawnWalker(World, {-3.0, 0.05, 0.0});
    World.Get<physics::CharacterControllerComponent>(Giant).CapsuleRadiusM = 0.8f;
    test::RecordedLog Log(core::LogCategory::Navigation);
    for (i32 Tick = 0; Tick < 5; ++Tick) {
        for (const world::EntityId Agent : {Walker, Giant}) {
            World.SendRequest(
                navigation::NavigationMoveRequest{.Agent = World.MakeRef(Agent), .Destination = {3.0, 0.0, 3.0}}
            );
        }
        REQUIRE(Engine.StepFrame());
    }
    CHECK(Log.Count(World.GetUuid(Giant).ToString(), "larger than") == 1);
    CHECK(Log.Count(World.GetUuid(Walker).ToString(), "larger than") == 0);
}
