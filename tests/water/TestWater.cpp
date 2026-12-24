#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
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
