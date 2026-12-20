#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <string>
#include <vector>

#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Matchers::ContainsSubstring;

namespace {

[[nodiscard]] std::vector<world::EntityId> SpawnChain(world::World& World, const char* Name, u32 Count) {
    std::vector<world::EntityId> Chain;
    for (u32 Index = 0; Index < Count; ++Index) {
        const world::EntityId Entity = World.Spawn(std::string{Name} + std::to_string(Index));
        World.AddOrReplace<world::TransformComponent>(Entity);
        if (!Chain.empty()) {
            World.AddOrReplace<world::ChildOfComponent>(Entity).Parent = World.MakeRef(Chain.back());
        }
        Chain.push_back(Entity);
    }
    return Chain;
}

}  // namespace

TEST_CASE("A parent is refused when the entity's own subtree would end too deep", "[world][hierarchy]") {
    world::World World;
    constexpr u32 MaxDepth = world::World::MaxTransformParentDepth;
    const std::vector<world::EntityId> Deep = SpawnChain(World, "Deep", MaxDepth);
    const std::vector<world::EntityId> Branch = SpawnChain(World, "Branch", 4u);
    const world::EntityId Leaf = World.Spawn("Leaf");

    CHECK(World.ValidateParent(Leaf, World.GetUuid(Deep[MaxDepth - 1u])));
    CHECK(World.ValidateParent(world::EntityId{}, World.GetUuid(Deep[MaxDepth - 1u])));

    CHECK(World.ValidateParent(Branch[0], World.GetUuid(Deep[MaxDepth - 4u])));
    const core::Result<void> TooDeep = World.ValidateParent(Branch[0], World.GetUuid(Deep[MaxDepth - 3u]));
    REQUIRE_FALSE(TooDeep);
    CHECK_THAT(TooDeep.error().Message, ContainsSubstring("deepest descendant"));
    CHECK(World.ValidateParent(Branch[2], World.GetUuid(Deep[MaxDepth - 3u])));
}

TEST_CASE(
    "A parent is refused when it closes a cycle, makes the chain too deep or is not alive",
    "[world][hierarchy]"
) {
    world::World World;
    constexpr u32 MaxDepth = world::World::MaxTransformParentDepth;
    const std::vector<world::EntityId> Chain = SpawnChain(World, "Chain", MaxDepth + 1u);
    const world::EntityId Leaf = World.Spawn("Leaf");

    CHECK(World.ValidateParent(Leaf, core::Uuid{}));

    const core::Result<void> Cycle = World.ValidateParent(Chain[0], World.GetUuid(Chain[2]));
    REQUIRE_FALSE(Cycle);
    CHECK(Cycle.error().Code == core::ErrorCode::InvalidData);
    CHECK_THAT(Cycle.error().Message, ContainsSubstring("cycle"));

    const core::Result<void> Deep = World.ValidateParent(Leaf, World.GetUuid(Chain.back()));
    REQUIRE_FALSE(Deep);
    CHECK_THAT(Deep.error().Message, ContainsSubstring("deeper than"));

    const core::Result<void> Gone = World.ValidateParent(Leaf, core::Uuid::FromName("not-spawned"));
    REQUIRE_FALSE(Gone);
    CHECK_THAT(Gone.error().Message, ContainsSubstring("is not an alive entity"));
}

TEST_CASE(
    "TransformPoint scales, turns and moves a local point; TransformVector skips the move",
    "[world][hierarchy]"
) {
    world::TransformComponent Place;
    Place.Position = core::WorldPosition64{10.0, 0.0, 0.0};
    Place.Rotation = glm::angleAxis(glm::radians(90.0f), core::Axis::Up);
    Place.Scale = core::Vec3{2.0f, 2.0f, 2.0f};

    const core::Vec3 Moved = Place.TransformVector(core::Vec3{1.0f, 0.0f, 0.0f});
    CHECK(glm::length(Moved - core::Vec3{0.0f, 0.0f, -2.0f}) < 1e-5f);
    const core::DVec3 Offset = Place.TransformPoint(core::Vec3{1.0f, 0.0f, 0.0f}).OffsetFrom(Place.Position);
    CHECK(glm::length(Offset - core::DVec3{0.0, 0.0, -2.0}) < 1e-5);
}

TEST_CASE("TryGet takes an EntityRef and finds nothing once its entity is gone", "[world][hierarchy]") {
    world::World World;
    const world::EntityId Entity = World.Spawn("held");
    World.AddOrReplace<world::TransformComponent>(Entity);
    const world::EntityRef Ref = World.MakeRef(Entity);

    CHECK(World.TryGet<world::TransformComponent>(Ref) == World.TryGet<world::TransformComponent>(Entity));
    CHECK(World.Despawn(Entity));
    CHECK(World.TryGet<world::TransformComponent>(Ref) == nullptr);
}

TEST_CASE("Transform sync observes retained edits, reparenting and loss of a parent transform", "[world][hierarchy]") {
    world::World World;
    const auto Child = World.Spawn();
    const auto Parent = World.Spawn();
    const auto Root = World.Spawn();
    World.AddOrReplace<world::TransformComponent>(Child).Position.X = 1.0;
    World.AddOrReplace<world::TransformComponent>(Parent).Position.X = 2.0;
    auto& Local = World.AddOrReplace<world::TransformComponent>(Root);
    Local.Position.X = 3.0;
    World.AddOrReplace<world::ChildOfComponent>(Child).Parent = World.MakeRef(Parent);
    World.AddOrReplace<world::ChildOfComponent>(Parent).Parent = World.MakeRef(Root);
    World.SyncTransforms();
    const auto& Global = World.Get<world::GlobalTransformComponent>(Child);
    CHECK(Global.Position.X == 6.0);
    World.SyncTransforms();
    Local.Position.X = 9.0;
    Local.MarkTeleported();
    World.AddOrReplace<world::VisibilityComponent>(Root).Value = world::Visibility::Hidden;
    World.SyncTransforms();
    CHECK(Global.Position.X == 12.0);
    CHECK(Global.TeleportSerial == 1);
    CHECK_FALSE(World.IsVisible(Child));
    World.Get<world::ChildOfComponent>(Child).Parent = World.MakeRef(Root);
    World.SyncTransforms();
    CHECK(Global.Position.X == 10.0);
    REQUIRE(World.Remove<world::TransformComponent>(Root));
    World.SyncTransforms();
    CHECK(World.Get<world::GlobalTransformComponent>(Child).Position.X == 1.0);
    CHECK(World.IsVisible(Child));
}
