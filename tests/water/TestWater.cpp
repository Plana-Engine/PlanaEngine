#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "PlayerInputGameModule.h"
#include "TestConsoleSilence.h"
#include "TestRecordedLog.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestTerrainModel.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/water/Water.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace {

using namespace plana;
using Catch::Approx;

struct WaterGame {
    test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;

    WaterGame() {
        REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-water-test")));
    }

    world::EntityId SpawnPool(const core::WorldPosition64& Surface, f32 DepthM) {
        world::World& World = Engine.GetWorld();
        const world::EntityId Pool = World.Spawn("Pool");
        World.AddOrReplace<world::TransformComponent>(Pool, world::TransformComponent{.Position = Surface});
        World.AddOrReplace<water::StillWaterComponent>(
            Pool,
            water::StillWaterComponent{.HalfExtentsXzM = {4.0f, 2.0f}, .DepthM = DepthM}
        );
        return Pool;
    }

    world::EntityId SpawnSea(const water::SeaComponent& Sea) {
        world::World& World = Engine.GetWorld();
        const world::EntityId Entity = World.Spawn("Sea");
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<water::SeaComponent>(Entity, Sea);
        return Entity;
    }

    // A box of 1 m: 1000 kg weighs as much as the water it takes the place of.
    world::EntityId SpawnBox(const core::WorldPosition64& Position, f32 MassKg) {
        world::World& World = Engine.GetWorld();
        const world::EntityId Box = World.Spawn("Box");
        World.AddOrReplace<world::TransformComponent>(Box, world::TransformComponent{.Position = Position});
        World.AddOrReplace<physics::ColliderComponent>(Box);
        World.AddOrReplace<physics::RigidBodyComponent>(Box).MassKg = MassKg;
        return Box;
    }

    core::WorldPosition64 PositionOf(world::EntityId Entity) {
        const auto* const Transform = Engine.GetWorld().TryGet<world::TransformComponent>(Entity);
        REQUIRE(Transform != nullptr);
        return Transform->Position;
    }

    std::optional<water::WaterInfo> Find(const core::WorldPosition64& Position) {
        return water::FindWater(water::WaterWorld(Engine.GetWorld()), Position);
    }
};

water::WaterInfo Found(const std::optional<water::WaterInfo>& Water) {
    REQUIRE(Water.has_value());
    return Water.value_or(water::WaterInfo{});
}

}  // namespace

TEST_CASE("Still water is found inside its rectangle, down to its bottom", "[water][runtime]") {
    WaterGame Game;
    const world::EntityId Pool = Game.SpawnPool({100.0, 5.0, -50.0}, 2.0f);
    Game.Engine.StepFrames(1);

    const water::WaterInfo Water = Found(Game.Find({103.0, 4.0, -51.0}));
    CHECK(Water.Water == Pool);
    CHECK(Water.Surface == core::WorldPosition64{103.0, 5.0, -51.0});
    CHECK(Water.DepthM == Approx(2.0f));
    CHECK(Water.VelocityMps == core::Vec3{0.0f});

    CHECK(Game.Find({103.0, 20.0, -51.0}));
    CHECK_FALSE(Game.Find({105.0, 4.0, -51.0}));
    CHECK_FALSE(Game.Find({103.0, 4.0, -53.0}));
    CHECK_FALSE(Game.Find({103.0, 0.0, -51.0}));
}

TEST_CASE("Of two waters over each other the one with the nearest surface is found", "[water][runtime]") {
    WaterGame Game;
    const world::EntityId Low = Game.SpawnPool({0.0, 0.0, 0.0}, 2.0f);
    const world::EntityId High = Game.SpawnPool({0.0, 10.0, 0.0}, 2.0f);
    Game.Engine.StepFrames(1);
    CHECK(Found(Game.Find({0.0, 1.0, 0.0})).Water == Low);
    CHECK(Found(Game.Find({0.0, 9.0, 0.0})).Water == High);
}

TEST_CASE("A body floats as deep as its weight, and a heavy one sinks", "[water][physics][runtime]") {
    WaterGame Game;
    Game.SpawnPool({0.0, 0.0, 0.0}, 30.0f);
    const world::EntityId Half = Game.SpawnBox({-2.0, 1.0, 0.0}, 500.0f);
    const world::EntityId Heavy = Game.SpawnBox({2.0, 1.0, 0.0}, 2000.0f);
    Game.Engine.StepFrames(600u);
    CHECK(Game.PositionOf(Half).Y == Approx(0.0).margin(0.05));
    CHECK(Game.PositionOf(Heavy).Y < -5.0);

    Game.Engine.StepFrames(1200u);
    CHECK_FALSE(Game.Engine.GetPhysicsWorld().IsBodyActive(Half));
}

TEST_CASE("A ragdoll floats, but a standing character does not", "[water][physics][ragdoll][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-water-ragdoll", "game://scenes/humanoid_showcase.scene.json");
    runtime::Runtime Engine;
    REQUIRE(test::StartPlayerInputGame(Engine, Config));
    world::World& World = Engine.GetWorld();
    Engine.StepFrames(8u);

    // The pool stands on the floor of the scene, 5 m deep.
    const world::EntityId Pool = World.Spawn("Pool");
    World.AddOrReplace<world::TransformComponent>(Pool, world::TransformComponent{.Position = {0.0, 5.0, 0.0}});
    World.AddOrReplace<water::StillWaterComponent>(
        Pool,
        water::StillWaterComponent{.HalfExtentsXzM = {100.0f, 100.0f}, .DepthM = 5.0f}
    );
    const world::EntityId Fallen = World.FindEntityByName("Mannequin");
    const world::EntityId Standing = World.FindEntityByName("VrmHeroine");
    REQUIRE(Fallen.IsValid());
    REQUIRE(Standing.IsValid());
    auto* const Ragdoll = World.TryGet<physics::RagdollComponent>(Fallen);
    REQUIRE(Ragdoll != nullptr);
    Ragdoll->AutoRecoverWhenSettled = false;
    const f64 StandingHeightM = World.Get<world::TransformComponent>(Standing).Position.Y;
    World.SendRequest(physics::RagdollActivateRequest{.Target = World.MakeRef(Fallen)});
    Engine.StepFrames(900u);

    const std::span<const physics::RagdollLimbPose> Limbs = Engine.GetPhysicsWorld().FindRagdollLimbPoses(Fallen);
    REQUIRE_FALSE(Limbs.empty());
    CHECK(Limbs.front().WorldPosition.Y == Approx(4.85).margin(0.25));
    CHECK(World.Get<world::TransformComponent>(Standing).Position.Y == Approx(StandingHeightM).margin(0.02));
}

TEST_CASE("A box rides the waves of a sea and never falls asleep on them", "[water][physics][runtime]") {
    WaterGame Game;
    Game.SpawnSea({.WindSpeedMps = 12.0f});
    const world::EntityId Box = Game.SpawnBox({0.0, 0.5, 0.0}, 500.0f);
    Game.Engine.StepFrames(300u);

    f64 LowestM = 100.0;
    f64 HighestM = -100.0;
    f64 FarthestFromSurfaceM = 0.0;
    for (u32 Second = 0; Second < 30u; ++Second) {
        Game.Engine.StepFrames(60u);
        const core::WorldPosition64 Position = Game.PositionOf(Box);
        const water::WaterInfo Water = Found(Game.Find(Position));
        LowestM = std::min(LowestM, Position.Y);
        HighestM = std::max(HighestM, Position.Y);
        FarthestFromSurfaceM = std::max(FarthestFromSurfaceM, std::abs(Position.Y - Water.Surface.Y));
        CHECK(Game.Engine.GetPhysicsWorld().IsBodyActive(Box));
    }
    CHECK(HighestM - LowestM > 0.4);
    CHECK(FarthestFromSurfaceM < 0.4);
}

TEST_CASE("The tide is the height of the sea entity", "[water][runtime]") {
    WaterGame Game;
    const world::EntityId Sea = Game.SpawnSea({});
    Game.Engine.StepFrames(1);
    const water::WaterInfo Low = Found(Game.Find({5.0, 0.0, 5.0}));
    Game.Engine.GetWorld().AddOrReplace<world::TransformComponent>(
        Sea,
        world::TransformComponent{.Position = {0.0, 2.0, 0.0}}
    );
    Game.Engine.StepFrames(1);
    const water::WaterInfo High = Found(Game.Find({5.0, 0.0, 5.0}));
    CHECK(High.Surface.Y - Low.Surface.Y == Approx(2.0).margin(0.05));
    CHECK_FALSE(Game.Find({3000.0, 0.0, 0.0}));
}

TEST_CASE("A box on the sea and the foam around it are the same after a rewind", "[water][runtime][rewind]") {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory Game("plana_sea_rewind");
    std::filesystem::create_directories(Game.Path / "scenes");
    test::WriteBytes(
        Game.Path / "scenes/sea.scene.json",
        R"({"schema_version": 5, "scene_name": "sea", "entities": [
            {"name": "Sea", "components": {"Transform": {}, "Sea": {"wind_speed_mps": 14}}},
            {"name": "Box", "components": {"Transform": {"position": [0, 1, 0]}, "Collider": {},
                "RigidBody": {"mass_kg": 500}}}]})"
    );
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-sea-rewind", "game://scenes/sea.scene.json");
    Config.GameContentRootDirectory = Game.Path.string();
    Config.DeterministicClock = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    const auto FoamNow = [&Engine] {
        const world::World& World = Engine.GetWorld();
        const auto* const Moving = World.TryGet<water::SeaRuntimeComponent>(World.FindEntityByName("Sea"));
        REQUIRE(Moving != nullptr);
        REQUIRE(Moving->Surface != nullptr);
        std::vector<f32> Foam;
        for (const water::SeaPoint& Point : Moving->Surface->Patches[0].Points) {
            Foam.push_back(Point.Foam);
        }
        return Foam;
    };

    constexpr u32 TicksBefore = 300;
    Engine.StepFrames(TicksBefore);
    const std::vector<f32> Foam = FoamNow();
    CHECK(std::ranges::max(Foam) > 0.0f);
    const std::string Hash = Engine.ComputeSimulationStateHash();
    Engine.StepFrames(200);
    REQUIRE(Engine.RewindTo(static_cast<f64>(TicksBefore) * Engine.GetConfig().GetFixedTimestepSec()));
    for (u32 Frame = 0; Frame < 1000 && Engine.GetRewindTimeline().Seeking; ++Frame) {
        Engine.StepFrames(1);
    }
    REQUIRE_FALSE(Engine.GetRewindTimeline().Seeking);
    CHECK(Engine.ComputeSimulationStateHash() == Hash);
    CHECK(FoamNow() == Foam);
}

TEST_CASE("A second sea is not drawn and is reported once", "[water][render_extract]") {
    WaterGame Game;
    world::World& World = Game.Engine.GetWorld();
    for (const f64 X : {0.0, 5000.0}) {
        const world::EntityId Sea = World.Spawn(X == 0.0 ? "NearSea" : "FarSea");
        World.AddOrReplace<world::TransformComponent>(Sea, world::TransformComponent{.Position = {X, 0.0, 0.0}});
        World.AddOrReplace<water::SeaComponent>(Sea).Material = core::MaterialPath("engine://materials/checker");
    }
    test::RecordedLog Log(core::LogCategory::Render, core::LogLevel::Error);
    for (i32 Frame = 0; Frame < 5; ++Frame) {
        REQUIRE(Game.Engine.StepFrame());
        CHECK(Game.Engine.BuildWorldRenderScene().Sea.has_value());
    }
    CHECK(Log.Count("Sea '", "one sea") == 1);
}
