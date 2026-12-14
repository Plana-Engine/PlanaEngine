#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <string>
#include <vector>

#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Matchers::ContainsSubstring;

namespace {

// A chain of Count entities, each the child of the one before; [0] is the root.
[[nodiscard]] std::vector<world::EntityId> SpawnChain(world::World& World, const char* Name, u32 Count) {
    std::vector<world::EntityId> Chain;
    for (u32 Index = 0; Index < Count; ++Index) {
        const world::EntityId Entity = World.Spawn(std::string{Name} + std::to_string(Index));
        World.AddOrReplace<world::TransformComponent>(Entity);
        if (!Chain.empty()) {
            World.AddOrReplace<world::ChildOfComponent>(
                Entity,
                world::ChildOfComponent{.Parent = World.MakeRef(Chain.back())}
            );
        }
        Chain.push_back(Entity);
    }
    return Chain;
}

}  // namespace

TEST_CASE("A parent is refused when the entity's own subtree would end too deep", "[world][hierarchy]") {
    world::World World;
    constexpr u32 MaxDepth = world::World::MaxTransformParentDepth;
    // Deep[Index] has Index ancestors.
    const std::vector<world::EntityId> Deep = SpawnChain(World, "Deep", MaxDepth);
    // Branch[0] has three levels of descendants below it.
    const std::vector<world::EntityId> Branch = SpawnChain(World, "Branch", 4u);
    const world::EntityId Leaf = World.Spawn("Leaf");

    // A lone entity may end exactly at the limit.
    CHECK(World.ValidateParent(Leaf, World.GetUuid(Deep[MaxDepth - 1u])));
    CHECK(World.ValidateParent(world::EntityId{}, World.GetUuid(Deep[MaxDepth - 1u])));

    // Under Deep[MaxDepth - 4] the branch's deepest entity has MaxDepth ancestors: allowed.
    CHECK(World.ValidateParent(Branch[0], World.GetUuid(Deep[MaxDepth - 4u])));
    // One level lower it would have MaxDepth + 1, though the branch root alone would fit.
    const core::Result<void> TooDeep = World.ValidateParent(Branch[0], World.GetUuid(Deep[MaxDepth - 3u]));
    REQUIRE_FALSE(TooDeep);
    CHECK_THAT(TooDeep.error().Message, ContainsSubstring("deepest descendant"));
    // The middle of the branch carries only its own descendants.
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
