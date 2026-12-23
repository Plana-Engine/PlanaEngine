#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <string>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Matchers::ContainsSubstring;

namespace {

void CheckFails(const core::Result<void>& Outcome, core::ErrorCode Code, const char* Text) {
    REQUIRE_FALSE(Outcome);
    CHECK(Outcome.error().Code == Code);
    CHECK_THAT(Outcome.error().Message, ContainsSubstring(Text));
}

}  // namespace

TEST_CASE("Component edits by name say why they are refused", "[world][ecs]") {
    world::World World;
    const world::EntityId Entity = World.Spawn("Box");
    const world::EntityId Gone = World.Spawn("Gone");
    REQUIRE(World.IsAlive(Gone));
    World.Despawn(Gone);
    const core::Json Move{{"Transform", {{"position", {1.0, 2.0, 3.0}}}}};

    CheckFails(
        World.ApplyEntityComponentsJson(Gone, Move, core::FieldFilter::All),
        core::ErrorCode::NotFound,
        "not alive"
    );
    CheckFails(
        World.ValidateEntityComponentsJson(Gone, Move, core::FieldFilter::All),
        core::ErrorCode::NotFound,
        "not alive"
    );
    CheckFails(World.RemoveEntityComponentsByName(Gone, {"Transform"}), core::ErrorCode::NotFound, "not alive");

    CheckFails(
        World.ApplyEntityComponentsJson(Entity, core::Json::MakeArray(), core::FieldFilter::All),
        core::ErrorCode::InvalidData,
        "must be a JSON object"
    );
    CheckFails(
        World
            .ApplyEntityComponentsJson(Entity, {{"NoSuchComponent", core::Json::MakeObject()}}, core::FieldFilter::All),
        core::ErrorCode::NotFound,
        "NoSuchComponent"
    );
    CheckFails(
        World
            .ApplyEntityComponentsJson(Entity, {{"GlobalTransform", core::Json::MakeObject()}}, core::FieldFilter::All),
        core::ErrorCode::Refused,
        "engine state"
    );
    CheckFails(
        World.ApplyEntityComponentsJson(Entity, {{"Transform", {{"position", "up"}}}}, core::FieldFilter::All),
        core::ErrorCode::InvalidData,
        "position"
    );
    CHECK_FALSE(World.Has<world::TransformComponent>(Entity));

    CheckFails(
        World.RemoveEntityComponentsByName(Entity, {"NoSuchComponent"}),
        core::ErrorCode::NotFound,
        "NoSuchComponent"
    );
    CheckFails(
        World.RemoveEntityComponentsByName(Entity, {"GlobalTransform"}),
        core::ErrorCode::Refused,
        "engine state"
    );

    REQUIRE(World.ApplyEntityComponentsJson(Entity, Move, core::FieldFilter::All));
    REQUIRE(World.ApplyEntityComponentsJson(
        Entity,
        {{"Transform", {{"position", {4.0, 5.0, 6.0}}}}},
        core::FieldFilter::All
    ));
    REQUIRE(World.Has<world::TransformComponent>(Entity));
    CHECK(World.Has<world::GlobalTransformComponent>(Entity));
    REQUIRE(World.RemoveEntityComponentsByName(Entity, {"Transform"}));
    CHECK_FALSE(World.Has<world::TransformComponent>(Entity));
    CHECK_FALSE(World.Has<world::GlobalTransformComponent>(Entity));
}

TEST_CASE("Only a committed change advances the transform revision", "[world][ecs]") {
    world::World World;
    const auto Entity = World.Spawn("Box");
    const auto& Pool = World.RegisterComponent<world::TransformComponent>();
    const auto Initial = World.AddOrReplace<world::TransformComponent>(Entity);
    const u64 Revision = Pool.GetRevision();
    World.Set(Entity, Initial);
    World.AddOrReplace<world::TransformComponent>(Entity, Initial);
    CHECK_FALSE(World.ApplyEntityComponentsJson(Entity, {{"Transform", {{"position", "up"}}}}, core::FieldFilter::All));
    CHECK(Pool.GetRevision() == Revision);

    World.SyncTransforms();
    const core::Json Move{{"Transform", {{"position", {1.0, 2.0, 3.0}}}}};
    REQUIRE(World.ApplyEntityComponentsJson(Entity, Move, core::FieldFilter::All));
    REQUIRE(World.ApplyEntityComponentsJson(Entity, Move, core::FieldFilter::All));
    CHECK(Pool.GetRevision() == Revision + 1);
    World.SyncTransforms();
    CHECK(World.Get<world::GlobalTransformComponent>(Entity).Position.X == 1.0);
}

TEST_CASE("A rejected component batch leaves values, membership and derived poses untouched", "[world][ecs]") {
    world::World World;
    const auto Entity = World.Spawn("Box");
    const auto& Pool = World.RegisterComponent<world::TransformComponent>();
    const core::Json Move{{"position", {2.0, 0.0, 0.0}}};
    const core::Json Invalid{{"Transform", Move}, {"Visibility", {{"value", "invalid"}}}};
    CHECK_FALSE(World.ApplyEntityComponentsJson(Entity, Invalid, core::FieldFilter::All));
    CHECK_FALSE(World.Has<world::TransformComponent>(Entity));
    CHECK_FALSE(World.Has<world::GlobalTransformComponent>(Entity));

    World.AddOrReplace<world::TransformComponent>(Entity);
    World.SyncTransforms();
    const u64 Before = Pool.GetRevision();
    CHECK_FALSE(World.ApplyEntityComponentsJson(Entity, Invalid, core::FieldFilter::All));
    CHECK_FALSE(World.ApplyEntityComponentsJson(
        Entity,
        {{"Transform", Move}, {"Unknown", core::Json::MakeObject()}},
        core::FieldFilter::All
    ));
    CHECK(Pool.GetRevision() == Before);
    CHECK(World.Get<world::TransformComponent>(Entity).Position.X == 0.0);
    CHECK_FALSE(World.Has<world::VisibilityComponent>(Entity));

    REQUIRE(World.ApplyEntityComponentsJson(
        Entity,
        {{"Transform", Move}, {"Visibility", {{"value", "Hidden"}}}},
        core::FieldFilter::All
    ));
    CHECK(Pool.GetRevision() == Before + 1);
    World.SyncTransforms();
    CHECK(World.Get<world::GlobalTransformComponent>(Entity).Position.X == 2.0);
    CHECK_FALSE(world::IsShown(World, Entity));
}
