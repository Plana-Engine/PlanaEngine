// Perception in a running Runtime: ai.perceive finds what an observer sees in its sight cone past the colliders, and
// the loudest noise it hears.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestSystem.h"
#include "plana/ai/Perception.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

// The observer at the origin looks down -Z (core::Axis::Forward) with the default senses: 15 m, 45 degrees each way.
world::EntityId SpawnObserver(world::World& World) {
    const world::EntityId Observer = World.Spawn("Observer");
    World.AddOrReplace<world::TransformComponent>(Observer);
    World.AddOrReplace<ai::PerceptionComponent>(Observer);
    return Observer;
}

world::EntityId SpawnTarget(world::World& World, const char* Name, core::WorldPosition64 Position) {
    const world::EntityId Target = World.Spawn(Name);
    World.AddOrReplace<world::TransformComponent>(Target).Position = Position;
    World.AddOrReplace<ai::PerceivableComponent>(Target);
    return Target;
}

// A 4 m wide, 3 m high wall across the view at Z.
void SpawnWall(world::World& World, f64 Z) {
    const world::EntityId Wall = World.Spawn("Wall");
    World.AddOrReplace<world::TransformComponent>(Wall).Position = {0.0, 1.5, Z};
    World.AddOrReplace<physics::ColliderComponent>(Wall).HalfExtents = {2.0f, 1.5f, 0.1f};
}

const ai::PerceptionRuntimeComponent& Perception(const world::World& World, world::EntityId Observer) {
    const auto* Found = World.TryGet<ai::PerceptionRuntimeComponent>(Observer);
    REQUIRE(Found != nullptr);
    return *Found;
}

// The noise SendTestNoise sends each tick (a system takes no captures); RangeM 0 sends none.
ai::NoiseRequest TestNoise{.RangeM = 0.0f};

void SendTestNoise(world::SystemWorld<world::Reads<>, world::Writes<>, world::Sends<ai::NoiseRequest>>& View) {
    if (TestNoise.RangeM > 0.0f) {
        View.SendRequest(TestNoise);
    }
}

}  // namespace

TEST_CASE("An observer sees the nearest perceivable entity in its sight cone", "[ai][perception][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-perception-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Observer = SpawnObserver(World);
    const world::EntityId Far = SpawnTarget(World, "Far", {0.0, 0.0, -10.0});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(World.Resolve(Perception(World, Observer).Seen) == Far);
    CHECK(Perception(World, Observer).SeenPosition.Z == Catch::Approx(-10.0));

    // A nearer one is seen instead; ones behind, too far or outside the cone are not.
    const world::EntityId Near = SpawnTarget(World, "Near", {1.0, 0.0, -4.0});
    SpawnTarget(World, "Behind", {0.0, 0.0, 2.0});
    SpawnTarget(World, "TooFar", {0.0, 0.0, -20.0});
    SpawnTarget(World, "Aside", {4.0, 0.0, -1.0});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(World.Resolve(Perception(World, Observer).Seen) == Near);

    // Walking out of the cone, the nearer one is lost and the far one is seen again.
    World.TryGet<world::TransformComponent>(Near)->Position = {6.0, 0.0, -2.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(World.Resolve(Perception(World, Observer).Seen) == Far);
    Engine.Shutdown();
}

TEST_CASE("A collider between an observer and a target hides the target", "[ai][perception][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-perception-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Observer = SpawnObserver(World);
    const world::EntityId Target = SpawnTarget(World, "Target", {0.0, 0.0, -8.0});
    SpawnWall(World, -4.0);
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK_FALSE(World.Resolve(Perception(World, Observer).Seen).IsValid());

    // Out from behind the wall it is seen.
    World.TryGet<world::TransformComponent>(Target)->Position = {5.0, 0.0, -8.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(World.Resolve(Perception(World, Observer).Seen) == Target);
    Engine.Shutdown();
}

TEST_CASE("An observer hears the loudest noise, fainter far away and through walls", "[ai][perception][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-perception-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Observer = SpawnObserver(World);
    const world::EntityId Maker = World.Spawn("NoiseMaker");
    World.AddOrReplace<world::TransformComponent>(Maker);
    const test::ScopedTestSystem Noises(
        Engine,
        world::MakeSystem({.Name = "test.noise", .Stage = world::SystemStage::PrePhysics}, &SendTestNoise)
    );
    // Behind the observer (hearing has no cone), at ear height, 2 m away from a 10 m noise: 0.8 of its loudness.
    TestNoise = {.Source = World.MakeRef(Maker), .Position = {0.0, 1.6, 2.0}, .RangeM = 10.0f};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Perception(World, Observer).HeardLevelFraction == Catch::Approx(0.8f));
    CHECK(World.Resolve(Perception(World, Observer).HeardSource) == Maker);
    CHECK(Perception(World, Observer).HeardPosition.Z == Catch::Approx(2.0));

    // Past its range nothing is heard, and the last noise is forgotten.
    TestNoise.Position = {0.0, 1.6, 12.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Perception(World, Observer).HeardLevelFraction == 0.0f);
    CHECK_FALSE(World.Resolve(Perception(World, Observer).HeardSource).IsValid());

    // 4 m away behind a wall: 0.6, halved by the wall.
    SpawnWall(World, 2.0);
    TestNoise.Position = {0.0, 1.6, 4.0};
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(Perception(World, Observer).HeardLevelFraction == Catch::Approx(0.3f));

    // Under the observer's threshold, it goes unheard: 0.1 through the wall is 0.05.
    TestNoise.Position = {0.0, 1.6, 9.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Perception(World, Observer).HeardLevelFraction == 0.0f);

    // An observer never hears its own noise.
    TestNoise = {.Source = World.MakeRef(Observer), .Position = {0.0, 1.6, 1.0}, .RangeM = 10.0f};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Perception(World, Observer).HeardLevelFraction == 0.0f);
    TestNoise = {.RangeM = 0.0f};
    Engine.Shutdown();
}
