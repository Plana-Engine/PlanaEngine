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
    // Deep[Index] has Index ancestors.
    const std::vector<world::EntityId> Deep = SpawnChain(World, "Deep", MaxDepth);
    // Branch[0] has three levels of descendants below it.
    const std::vector<world::EntityId> Branch = SpawnChain(World, "Branch", 4u);
    const world::EntityId Leaf = World.Spawn("Leaf");

    std::string Error;
    // A lone entity may end exactly at the limit.
    CHECK(World.ValidateParent(Leaf, World.GetUuid(Deep[MaxDepth - 1u]), Error));
    CHECK(World.ValidateParent(world::EntityId{}, World.GetUuid(Deep[MaxDepth - 1u]), Error));

    // Under Deep[MaxDepth - 4] the branch's deepest entity has MaxDepth ancestors: allowed.
    CHECK(World.ValidateParent(Branch[0], World.GetUuid(Deep[MaxDepth - 4u]), Error));
    // One level lower it would have MaxDepth + 1, though the branch root alone would fit.
    Error.clear();
    CHECK_FALSE(World.ValidateParent(Branch[0], World.GetUuid(Deep[MaxDepth - 3u]), Error));
    CHECK_THAT(Error, ContainsSubstring("deepest descendant"));
    // The middle of the branch carries only its own descendants.
    CHECK(World.ValidateParent(Branch[2], World.GetUuid(Deep[MaxDepth - 3u]), Error));
}
