#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestSystem.h"
#include "plana/ai/Perception.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

using plana::operator""_id;

namespace {

using namespace plana;

world::EntityId SpawnObserver(world::World& World) {
    const world::EntityId Observer = World.Spawn("Observer");
    World.AddOrReplace<world::TransformComponent>(Observer);
    World.AddOrReplace<ai::PerceptionComponent>(Observer);
    return Observer;
}

world::EntityId SpawnTarget(world::World& World, const char* Name, core::WorldPosition64 Position) {
    const world::EntityId Target = World.Spawn(Name);
    World.AddOrReplace<world::TransformComponent>(Target, world::TransformComponent{.Position = Position});
    World.AddOrReplace<ai::PerceivableComponent>(Target);
    return Target;
}

void SpawnWall(world::World& World, f64 Z) {
    const world::EntityId Wall = World.Spawn("Wall");
    World.AddOrReplace<world::TransformComponent>(Wall, world::TransformComponent{.Position = {0.0, 1.5, Z}});
    World.AddOrReplace<physics::ColliderComponent>(Wall).HalfExtentsM = {2.0f, 1.5f, 0.1f};
}

const ai::PerceptionRuntimeComponent& Perception(const world::World& World, world::EntityId Observer) {
    const auto* Found = World.TryGet<ai::PerceptionRuntimeComponent>(Observer);
    REQUIRE(Found != nullptr);
    return *Found;
}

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

    const world::EntityId Near = SpawnTarget(World, "Near", {1.0, 0.0, -4.0});
    SpawnTarget(World, "Behind", {0.0, 0.0, 2.0});
    SpawnTarget(World, "TooFar", {0.0, 0.0, -20.0});
    SpawnTarget(World, "Aside", {4.0, 0.0, -1.0});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(World.Resolve(Perception(World, Observer).Seen) == Near);

    {
        auto Edited = World.Get<world::TransformComponent>(Near);
        Edited.Position = {6.0, 0.0, -2.0};
        World.Set(Near, Edited);
    }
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

    {
        auto Edited = World.Get<world::TransformComponent>(Target);
        Edited.Position = {5.0, 0.0, -8.0};
        World.Set(Target, Edited);
    }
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
    TestNoise = {.Source = World.MakeRef(Maker), .Position = {0.0, 1.6, 2.0}, .RangeM = 10.0f};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Perception(World, Observer).HeardLevelFraction == Catch::Approx(0.8f));
    CHECK(World.Resolve(Perception(World, Observer).HeardSource) == Maker);
    CHECK(Perception(World, Observer).HeardPosition.Z == Catch::Approx(2.0));

    TestNoise.Position = {0.0, 1.6, 12.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Perception(World, Observer).HeardLevelFraction == 0.0f);
    CHECK_FALSE(World.Resolve(Perception(World, Observer).HeardSource).IsValid());

    SpawnWall(World, 2.0);
    TestNoise.Position = {0.0, 1.6, 4.0};
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(Perception(World, Observer).HeardLevelFraction == Catch::Approx(0.3f));

    TestNoise.Position = {0.0, 1.6, 9.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Perception(World, Observer).HeardLevelFraction == 0.0f);

    TestNoise = {.Source = World.MakeRef(Observer), .Position = {0.0, 1.6, 1.0}, .RangeM = 10.0f};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Perception(World, Observer).HeardLevelFraction == 0.0f);
    TestNoise = {.RangeM = 0.0f};
    Engine.Shutdown();
}

TEST_CASE("Sight includes range boundaries and resolves equal distances in entity order", "[ai][perception][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-perception-order")));
    world::World& World = Engine.GetWorld();
    const auto Observer = SpawnObserver(World);
    auto& Senses = World.Get<ai::PerceptionComponent>(Observer);
    Senses.EyeHeightM = 1.0f;
    Senses.SightRangeM = 5.0f;
    const auto Right = SpawnTarget(World, "Right", {3.0, 0.0, -4.0});
    const auto Left = SpawnTarget(World, "Left", {-3.0, 0.0, -4.0});
    SpawnTarget(World, "Distant", {100.0, 0.0, -4.0});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(World.Resolve(Perception(World, Observer).Seen) == Left);
    {
        auto Edited = World.Get<world::TransformComponent>(Left);
        Edited.Position.Z = -200.0;
        World.Set(Left, Edited);
    }
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(World.Resolve(Perception(World, Observer).Seen) == Right);
    {
        auto Edited = World.Get<world::TransformComponent>(Right);
        Edited.Position = {0.0, 0.0, -5.0};
        World.Set(Right, Edited);
    }
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(World.Resolve(Perception(World, Observer).Seen) == Right);
    Senses.SightRangeM = 0.0f;
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK_FALSE(Perception(World, Observer).Seen.IsSet());
    Engine.Shutdown();
}

TEST_CASE("A crowd hides nobody, and a noise made inside a wall is behind no wall", "[ai][perception][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-perception-crowd")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Observer = SpawnObserver(World);
    const world::EntityId Target = SpawnTarget(World, "Target", {0.0, 0.0, -8.0});
    const world::EntityId Bystander = World.Spawn("Bystander");
    World.AddOrReplace<world::TransformComponent>(Bystander, world::TransformComponent{.Position = {0.0, 0.0, -4.0}});
    World.AddOrReplace<physics::CharacterControllerComponent>(Bystander);
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(World.Resolve(Perception(World, Observer).Seen) == Target);

    const world::EntityId Maker = World.Spawn("NoiseMaker");
    World.AddOrReplace<world::TransformComponent>(Maker);
    const test::ScopedTestSystem Noises(
        Engine,
        world::MakeSystem({.Name = "test.noise", .Stage = world::SystemStage::PrePhysics}, &SendTestNoise)
    );
    SpawnWall(World, 4.0);
    TestNoise = {.Source = World.MakeRef(Maker), .Position = {0.0, 1.6, 4.0}, .RangeM = 10.0f};
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(Perception(World, Observer).HeardLevelFraction == Catch::Approx(0.6f));
    TestNoise = {.RangeM = 0.0f};
    Engine.Shutdown();
}

TEST_CASE("Only layers marked as walls hide a target and muffle a noise", "[ai][perception][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-perception-layers")));
    world::World& World = Engine.GetWorld();
    REQUIRE(World.PatchTuning(
        "physics_layers",
        core::Json{
            {"layers",
             {{"fence", {{"collides_with", {"default"}}, {"is_wall", true}}},
              {"smoke", {{"collides_with", {"default"}}}}}},
        }
    ));
    const world::EntityId Observer = SpawnObserver(World);
    const world::EntityId Target = SpawnTarget(World, "Target", {0.0, 0.0, -8.0});
    SpawnWall(World, -4.0);
    const world::EntityId Obstacle = World.Find<physics::ColliderComponent>();
    const world::EntityId Maker = World.Spawn("NoiseMaker");
    World.AddOrReplace<world::TransformComponent>(Maker);
    const test::ScopedTestSystem Noises(
        Engine,
        world::MakeSystem({.Name = "test.noise", .Stage = world::SystemStage::PrePhysics}, &SendTestNoise)
    );
    TestNoise = {.Source = World.MakeRef(Maker), .Position = {0.0, 1.6, -5.0}, .RangeM = 10.0f};
    const auto PutObstacleOn = [&](core::StringId Layer) {
        World.Get<physics::ColliderComponent>(Obstacle).Layer = Layer;
        REQUIRE(Engine.StepFrames(2) == 2ULL);
    };

    for (const core::StringId Wall : {physics::DefaultPhysicsLayer, "fence"_id}) {
        CAPTURE(Wall.GetText());
        PutObstacleOn(Wall);
        CHECK_FALSE(World.Resolve(Perception(World, Observer).Seen).IsValid());
        CHECK(Perception(World, Observer).HeardLevelFraction == Catch::Approx(0.25f));
    }
    for (const core::StringId SeeThrough :
         {physics::DebrisPhysicsLayer, physics::RagdollPhysicsLayer, physics::HitboxPhysicsLayer, "smoke"_id}) {
        CAPTURE(SeeThrough.GetText());
        PutObstacleOn(SeeThrough);
        CHECK(World.Resolve(Perception(World, Observer).Seen) == Target);
        CHECK(Perception(World, Observer).HeardLevelFraction == Catch::Approx(0.5f));
    }
    TestNoise = {.RangeM = 0.0f};
    Engine.Shutdown();
}
