#include <catch2/catch_test_macros.hpp>
#include <concepts>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

std::vector<world::EntityId> ChildrenOf(const world::World& Source, world::EntityId Parent) {
    const std::span<const world::EntityId> Children = Source.ChildrenOf(Parent);
    return {Children.begin(), Children.end()};
}

void Attach(world::World& Target, world::EntityId Child, world::EntityId Parent) {
    Target.AddOrReplace<world::ChildOfComponent>(Child, world::ChildOfComponent{.Parent = Target.MakeRef(Parent)});
}

// A ChildOf is only read: no writable reference to it can be asked for, so World::ChildrenOf never misses a change.
template <typename WorldType>
concept HandsOutWritableChildOf = requires(WorldType& Target, world::EntityId Entity) {
    { *Target.template TryGet<world::ChildOfComponent>(Entity) } -> std::same_as<world::ChildOfComponent&>;
} || requires(WorldType& Target, world::EntityId Entity) {
    Target.template GetOrAdd<world::ChildOfComponent>(Entity);
} || requires(WorldType& Target, world::EntityId Entity) {
    { Target.template AddOrReplace<world::ChildOfComponent>(Entity) } -> std::same_as<world::ChildOfComponent&>;
};
static_assert(!HandsOutWritableChildOf<world::World>);

}  // namespace

TEST_CASE("ChildrenOf lists children in the order they were attached", "[world][hierarchy]") {
    world::World Target;
    const world::EntityId Parent = Target.Spawn("Parent");
    const world::EntityId First = Target.Spawn("First");
    const world::EntityId Second = Target.Spawn("Second");
    const world::EntityId Third = Target.Spawn("Third");
    Attach(Target, Third, Parent);
    Attach(Target, First, Parent);
    Attach(Target, Second, Parent);
    CHECK(ChildrenOf(Target, Parent) == std::vector{Third, First, Second});
    CHECK(Target.ChildrenOf(First).empty());

    SECTION("Writing the same parent again keeps the child's place") {
        Attach(Target, Third, Parent);
        CHECK(ChildrenOf(Target, Parent) == std::vector{Third, First, Second});
    }
    SECTION("Removing a middle sibling's ChildOf keeps the others in order") {
        REQUIRE(Target.Remove<world::ChildOfComponent>(First));
        CHECK(ChildrenOf(Target, Parent) == std::vector{Third, Second});
    }
    SECTION("Despawning a middle sibling keeps the others in order, and a new child goes last") {
        REQUIRE(Target.Despawn(First));
        CHECK(ChildrenOf(Target, Parent) == std::vector{Third, Second});
        // The new entity takes First's freed slot, so its EntityId sorts before Second's; it is still attached last.
        const world::EntityId Fourth = Target.Spawn("Fourth");
        REQUIRE(Fourth < Second);
        Attach(Target, Fourth, Parent);
        CHECK(ChildrenOf(Target, Parent) == std::vector{Third, Second, Fourth});
    }
    SECTION("A child whose parent changes leaves the old parent and goes last under the new one") {
        const world::EntityId Other = Target.Spawn("Other");
        const world::EntityId Existing = Target.Spawn("Existing");
        Attach(Target, Existing, Other);
        Attach(Target, First, Other);
        CHECK(ChildrenOf(Target, Parent) == std::vector{Third, Second});
        CHECK(ChildrenOf(Target, Other) == std::vector{Existing, First});
    }
    SECTION("Despawning the parent despawns the children; its freed slot has none") {
        REQUIRE(Target.Despawn(Parent));
        CHECK_FALSE(Target.IsAlive(First));
        CHECK(Target.ChildrenOf(Parent).empty());
        const world::EntityId Reused = Target.Spawn("Reused");
        CHECK(Target.ChildrenOf(Reused).empty());
    }
    SECTION("Clearing the world drops every entry") {
        const core::Uuid ParentUuid = Target.GetUuid(Parent);
        Target.Clear();
        const world::EntityId Again = Target.SpawnWithUuid("Again", ParentUuid);
        CHECK(Target.ChildrenOf(Again).empty());
    }
}

TEST_CASE("ChildrenOf follows ChildOf changes made by name, by Commands and by patches", "[world][hierarchy]") {
    world::World Target;
    const world::EntityId Parent = Target.Spawn("Parent");
    const world::EntityId Other = Target.Spawn("Other");
    const world::EntityId Child = Target.Spawn("Child");
    const auto ChildOfJson = [&](world::EntityId NewParent) {
        core::Json Components = core::Json::MakeObject();
        Components["ChildOf"]["parent"] = Target.GetUuid(NewParent).ToString();
        return Components;
    };

    REQUIRE(Target.ApplyEntityComponentsJson(Child, ChildOfJson(Parent)));
    CHECK(ChildrenOf(Target, Parent) == std::vector{Child});
    REQUIRE(Target.ApplyEntityComponentsJson(Child, ChildOfJson(Other)));
    CHECK(Target.ChildrenOf(Parent).empty());
    CHECK(ChildrenOf(Target, Other) == std::vector{Child});
    REQUIRE(Target.RemoveEntityComponentsByName(Child, {"ChildOf"}));
    CHECK(Target.ChildrenOf(Other).empty());

    Target.GetCommands().Insert(Child, world::ChildOfComponent{.Parent = Target.MakeRef(Parent)});
    Target.ApplyCommands();
    CHECK(ChildrenOf(Target, Parent) == std::vector{Child});
    Target.GetCommands().Remove<world::ChildOfComponent>(Child);
    Target.ApplyCommands();
    CHECK(Target.ChildrenOf(Parent).empty());
}

TEST_CASE("A child written before its parent exists is listed under it once it does", "[world][hierarchy]") {
    world::World Target;
    const core::Uuid LaterParent = core::Uuid::FromSeed(7u, 1u);
    const world::EntityId Child = Target.Spawn("Child");
    Target.AddOrReplace<world::ChildOfComponent>(
        Child,
        world::ChildOfComponent{.Parent = world::EntityRef{.Id = LaterParent}}
    );
    const world::EntityId Parent = Target.SpawnWithUuid("Parent", LaterParent);
    CHECK(ChildrenOf(Target, Parent) == std::vector{Child});
    REQUIRE(Target.Despawn(Parent));
    CHECK_FALSE(Target.IsAlive(Child));
}

TEST_CASE("A scene loaded with children before their parent has the same children", "[world][hierarchy][scene]") {
    world::World Source;
    const world::EntityId Root = Source.Spawn("Root");
    const world::EntityId Left = Source.Spawn("Left");
    const world::EntityId Right = Source.Spawn("Right");
    const world::EntityId Leaf = Source.Spawn("Leaf");
    for (const world::EntityId Entity : {Root, Left, Right, Leaf}) {
        (void)Source.AddOrReplace<world::TransformComponent>(Entity);
    }
    Attach(Source, Left, Root);
    Attach(Source, Right, Root);
    Attach(Source, Leaf, Right);

    // Children first in the file: each ChildOf names a parent the load has not made yet.
    core::Json Scene = world::SceneSerializer::ToJson(Source);
    core::Json Reversed = core::Json::MakeArray();
    for (const core::Json& Entry : std::views::reverse(Scene["entities"].Elements())) {
        Reversed.PushBack(Entry);
    }
    Scene["entities"] = std::move(Reversed);

    world::World Loaded;
    REQUIRE(world::SceneSerializer::FromJson(Loaded, Scene));
    // Loading the scene again (a reload) starts the index over.
    REQUIRE(world::SceneSerializer::FromJson(Loaded, Scene));
    const auto Find = [&](const char* Name) {
        return Loaded.FindEntityByName(Name);
    };
    // Right comes before Left in the reversed file, so it was attached first.
    CHECK(ChildrenOf(Loaded, Find("Root")) == std::vector{Find("Right"), Find("Left")});
    CHECK(ChildrenOf(Loaded, Find("Right")) == std::vector{Find("Leaf")});
    CHECK(Loaded.CollectWithDescendants(Find("Root")).size() == 4u);
}
