#include <catch2/catch_test_macros.hpp>
#include <utility>

#include "PlayerJoin.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("JoinPlayer makes the slot's Player once, controlling nothing", "[runtime][player]") {
    using namespace plana;
    world::World World;
    runtime::Runtime::RegisterEngineComponents(World);

    const world::EntityId Joined = runtime::JoinPlayer(World, 0);
    REQUIRE(Joined.IsValid());
    CHECK(World.TryGet<world::NameComponent>(Joined)->Name == "PlayerSlot0");
    CHECK(World.IsSpawnedAtRuntime(Joined));
    const auto* Player = World.TryGet<gameplay::PlayerComponent>(Joined);
    REQUIRE(Player != nullptr);
    CHECK(Player->Slot == 0u);
    CHECK_FALSE(World.Resolve(Player->Controlled).IsValid());
    const auto* Joins = std::as_const(World).TryGetResource<gameplay::JoinedPlayers>();
    REQUIRE(Joins != nullptr);
    REQUIRE(Joins->Players.size() == 1u);
    CHECK(World.Resolve(Joins->Players[0]) == Joined);

    // The slot is joined already: the same Player, no second join.
    CHECK(runtime::JoinPlayer(World, 0) == Joined);
    CHECK(Joins->Players.size() == 1u);

    // The slot names the Uuid: every world (a replay, a peer) joins it with the same one; another slot differs.
    world::World Replay;
    runtime::Runtime::RegisterEngineComponents(Replay);
    CHECK(Replay.GetUuid(runtime::JoinPlayer(Replay, 0)) == World.GetUuid(Joined));
    CHECK(World.GetUuid(runtime::JoinPlayer(World, 1)) != World.GetUuid(Joined));
}
