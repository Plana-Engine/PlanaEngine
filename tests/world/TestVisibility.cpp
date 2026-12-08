#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string>

#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

[[nodiscard]] world::EntityId SpawnPlaced(world::World& World, const char* Name, world::EntityId Parent = {}) {
    const world::EntityId Entity = World.Spawn(Name);
    World.AddOrReplace<world::TransformComponent>(Entity);
    if (Parent.IsValid()) {
        World.AddOrReplace<world::ChildOfComponent>(Entity).Parent = World.MakeRef(Parent);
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
    World.AddOrReplace<world::VisibilityComponent>(Shown).Value = world::Visibility::Visible;

    // Every placed entity gets a GlobalVisibility with its Transform; without a Visibility it is visible.
    REQUIRE(World.Has<world::GlobalVisibilityComponent>(Root));
    World.SyncTransforms();
    for (const world::EntityId Entity : {Root, Child, Grandchild, Shown}) {
        CHECK(World.IsVisible(Entity));
    }

    World.AddOrReplace<world::VisibilityComponent>(Root).Value = world::Visibility::Hidden;
    World.SyncTransforms();
    CHECK_FALSE(World.IsVisible(Root));
    CHECK_FALSE(World.IsVisible(Child));
    CHECK_FALSE(World.IsVisible(Grandchild));
    CHECK(World.IsVisible(Shown));

    // Inherited is the same as no Visibility; showing the root again shows its subtree.
    World.AddOrReplace<world::VisibilityComponent>(Child).Value = world::Visibility::Inherited;
    REQUIRE(World.Remove<world::VisibilityComponent>(Root));
    World.SyncTransforms();
    CHECK(World.IsVisible(Child));
    CHECK(World.IsVisible(Grandchild));

    // A Transform added to a Hidden entity starts hidden before the next SyncTransforms; without a Transform the entity
    // has no GlobalVisibility and counts as visible.
    const world::EntityId Late = World.Spawn("Late");
    World.AddOrReplace<world::VisibilityComponent>(Late).Value = world::Visibility::Hidden;
    World.AddOrReplace<world::TransformComponent>(Late);
    CHECK_FALSE(World.IsVisible(Late));
    REQUIRE(World.Remove<world::TransformComponent>(Late));
    CHECK_FALSE(World.Has<world::GlobalVisibilityComponent>(Late));
    CHECK(World.IsVisible(Late));
}

TEST_CASE("GlobalVisibility is runtime only and refuses name-based writes", "[world][visibility]") {
    world::World World;
    const world::EntityId Entity = SpawnPlaced(World, "Lamp");
    World.AddOrReplace<world::VisibilityComponent>(Entity).Value = world::Visibility::Hidden;
    World.SyncTransforms();

    const nlohmann::json Saved = World.SerializeEntity(Entity);
    REQUIRE(Saved.contains("components"));
    const nlohmann::json& Components = Saved["components"];
    REQUIRE(Components.contains("Visibility"));
    CHECK(Components["Visibility"]["value"] == "Hidden");
    CHECK_FALSE(Components.contains("GlobalVisibility"));

    std::string Error;
    CHECK_FALSE(World.ApplyEntityComponentsJson(Entity, {{"GlobalVisibility", {{"visible", true}}}}, Error));
    CHECK_FALSE(World.IsVisible(Entity));
}
