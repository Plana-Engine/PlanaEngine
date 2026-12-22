#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

// A dynamic ball that floats in place: no gravity, no velocity, so only an edit moves it.
[[nodiscard]] world::EntityId SpawnFloatingBall(runtime::Runtime& Engine) {
    world::World& LiveWorld = Engine.GetWorld();
    const world::EntityId Ball = LiveWorld.Spawn("Ball");
    REQUIRE(LiveWorld.ApplyEntityComponentsJson(
        Ball,
        core::Json{
            {"Transform", {{"position", {0.0, 2.0, 0.0}}}},
            {"RigidBody", {{"gravity_factor", 0.0}, {"linear_damping_per_sec", 0.0}}},
            {"Collider", {{"shape", "Sphere"}, {"radius_m", 0.25}}},
        },
        core::FieldFilter::All
    ));
    REQUIRE(Engine.StepFrames(2) == 2u);
    return Ball;
}

[[nodiscard]] f64 PositionX(const runtime::Runtime& Engine, world::EntityId Entity) {
    return Engine.GetWorld().Get<world::TransformComponent>(Entity).Position.X;
}

}  // namespace

TEST_CASE("An edit moves a body physics moves, where a bare component write is undone", "[runtime][edit]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("entity_edits")));
    const world::EntityId Ball = SpawnFloatingBall(Engine);

    // Writing the component alone leaves the physics body where it was, and the next tick puts the Transform back.
    REQUIRE(Engine.GetWorld().ApplyEntityComponentsJson(
        Ball,
        core::Json{{"Transform", {{"position", {4.0, 2.0, 0.0}}}}},
        core::FieldFilter::All
    ));
    REQUIRE(Engine.StepFrames(1) == 1u);
    CHECK(PositionX(Engine, Ball) == Catch::Approx(0.0).margin(1e-3));

    REQUIRE(Engine.EditEntityComponents(
        Ball,
        core::Json{{"Transform", {{"position", {4.0, 2.0, 0.0}}}}},
        core::FieldFilter::Editable
    ));
    CHECK(Engine.GetWorld().Get<world::GlobalTransformComponent>(Ball).Position.X == Catch::Approx(4.0));
    REQUIRE(Engine.StepFrames(1) == 1u);
    CHECK(PositionX(Engine, Ball) == Catch::Approx(4.0).margin(1e-3));
}

TEST_CASE("An edit with a bad value changes nothing", "[runtime][edit]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("entity_edits_refused")));
    const world::EntityId Ball = SpawnFloatingBall(Engine);

    CHECK_FALSE(Engine.EditEntityComponents(
        Ball,
        core::Json{{"Transform", {{"position", "far away"}}}},
        core::FieldFilter::Editable
    ));
    CHECK_FALSE(Engine.EditEntityComponents(
        Ball,
        core::Json{{"Transform", {{"no_such_field", 1.0}}}},
        core::FieldFilter::Editable
    ));
    CHECK_FALSE(Engine.EditEntityComponents(
        Ball,
        core::Json{{"RigidBodyRuntime", {{"has_body", false}}}},
        core::FieldFilter::Editable
    ));
    REQUIRE(Engine.StepFrames(1) == 1u);
    CHECK(PositionX(Engine, Ball) == Catch::Approx(0.0).margin(1e-3));
}
