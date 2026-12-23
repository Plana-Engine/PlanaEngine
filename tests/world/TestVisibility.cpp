#include <catch2/catch_test_macros.hpp>
#include <string>

#include "plana/core/Json.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

[[nodiscard]] world::EntityId SpawnPlaced(world::World& World, const char* Name, world::EntityId Parent = {}) {
    const world::EntityId Entity = World.Spawn(Name);
    World.AddOrReplace<world::TransformComponent>(Entity);
    if (Parent.IsValid()) {
        World.AddOrReplace<world::ChildOfComponent>(Entity, world::ChildOfComponent{.Parent = World.MakeRef(Parent)});
    }
    return Entity;
}

}  // namespace

TEST_CASE("A Hidden parent hides the children that inherit; Visible shows a child anyway", "[world][visibility]") {
    world::World World;
    const world::EntityId Root = SpawnPlaced(World, "Root");
    const world::EntityId Child = SpawnPlaced(World, "Child", Root);
    const world::EntityId Grandchild = SpawnPlaced(World, "Grandchild", Child);
    const world::EntityId Shown = SpawnPlaced(World, "Shown", Child);
    World.AddOrReplace<world::VisibilityComponent>(
        Shown,
        world::VisibilityComponent{.Value = world::Visibility::Visible}
    );

    REQUIRE(World.Has<world::GlobalVisibilityComponent>(Root));
    World.SyncTransforms();
    for (const world::EntityId Entity : {Root, Child, Grandchild, Shown}) {
        CHECK(world::IsShown(World, Entity));
    }

    World.AddOrReplace<world::VisibilityComponent>(
        Root,
        world::VisibilityComponent{.Value = world::Visibility::Hidden}
    );
    World.SyncTransforms();
    CHECK_FALSE(world::IsShown(World, Root));
    CHECK_FALSE(world::IsShown(World, Child));
    CHECK_FALSE(world::IsShown(World, Grandchild));
    CHECK(world::IsShown(World, Shown));

    World.AddOrReplace<world::VisibilityComponent>(
        Child,
        world::VisibilityComponent{.Value = world::Visibility::Inherited}
    );
    World.Remove<world::VisibilityComponent>(Root);
    World.SyncTransforms();
    CHECK(world::IsShown(World, Child));
    CHECK(world::IsShown(World, Grandchild));

    const world::EntityId Late = World.Spawn("Late");
    World.AddOrReplace<world::VisibilityComponent>(
        Late,
        world::VisibilityComponent{.Value = world::Visibility::Hidden}
    );
    World.AddOrReplace<world::TransformComponent>(Late);
    CHECK_FALSE(world::IsShown(World, Late));
    World.Remove<world::TransformComponent>(Late);
    CHECK_FALSE(World.Has<world::GlobalVisibilityComponent>(Late));
    CHECK(world::IsShown(World, Late));
}

TEST_CASE("GlobalVisibility is runtime only and refuses name-based writes", "[world][visibility]") {
    world::World World;
    const world::EntityId Entity = SpawnPlaced(World, "Lamp");
    World.AddOrReplace<world::VisibilityComponent>(
        Entity,
        world::VisibilityComponent{.Value = world::Visibility::Hidden}
    );
    World.SyncTransforms();

    const core::Json Saved = World.SerializeEntity(Entity, core::FieldFilter::Saved);
    REQUIRE(Saved.Contains("components"));
    const core::Json& Components = Saved["components"];
    REQUIRE(Components.Contains("Visibility"));
    CHECK(Components["Visibility"]["value"] == "Hidden");
    CHECK_FALSE(Components.Contains("GlobalVisibility"));

    CHECK_FALSE(
        World.ApplyEntityComponentsJson(Entity, {{"GlobalVisibility", {{"visible", true}}}}, core::FieldFilter::All)
    );
    CHECK_FALSE(world::IsShown(World, Entity));
}
