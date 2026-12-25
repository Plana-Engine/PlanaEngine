#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "PlayerJoin.h"
#include "plana/core/PersonId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/Player.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

const core::PersonId Ann{core::Uuid::FromName("plana://test/person/ann")};
const core::PersonId Ben{core::Uuid::FromName("plana://test/person/ben")};

[[nodiscard]] usize CountPlayers(const world::World& World) {
    usize Count = 0;
    World.Each<gameplay::PlayerComponent>([&Count](world::EntityId, const gameplay::PlayerComponent&) {
        ++Count;
    });
    return Count;
}

[[nodiscard]] world::EntityId SpawnHero(world::World& World, const char* Name) {
    return World.Spawn(Name);
}

}  // namespace

TEST_CASE("JoinPlayer makes a person's Player once, controlling nothing", "[runtime][player]") {
    world::World World;
    runtime::Runtime::RegisterEngineComponents(World);

    const world::EntityId Joined = runtime::JoinPlayer(World, {.Person = Ann, .Slot = 0u});
    REQUIRE(Joined.IsValid());
    CHECK(World.Get<world::NameComponent>(Joined).Name == "PlayerSlot0");
    CHECK(World.IsSpawnedAtRuntime(Joined));
    const auto* Player = World.TryGet<gameplay::PlayerComponent>(Joined);
    REQUIRE(Player != nullptr);
    CHECK(Player->Person == Ann);
    CHECK(Player->Slot == 0u);
    CHECK(Player->Connected);
    CHECK_FALSE(World.Resolve(Player->Controlled).IsValid());
    CHECK(World.Get<gameplay::PlayerRuntimeComponent>(Joined).Joining);

    CHECK(runtime::JoinPlayer(World, {.Person = Ann, .Slot = 0u}) == Joined);
    CHECK(CountPlayers(World) == 1u);

    world::World Replay;
    runtime::Runtime::RegisterEngineComponents(Replay);
    CHECK(Replay.GetUuid(runtime::JoinPlayer(Replay, {.Person = Ann, .Slot = 0u})) == World.GetUuid(Joined));
    CHECK(World.GetUuid(runtime::JoinPlayer(World, {.Person = Ben})) != World.GetUuid(Joined));
}

TEST_CASE("A person who comes back steers the same entity again", "[runtime][player]") {
    world::World World;
    runtime::Runtime::RegisterEngineComponents(World);
    const world::EntityId Joined = runtime::JoinPlayer(World, {.Person = Ben});
    const world::EntityId Hero = SpawnHero(World, "Hero");
    World.Get<gameplay::PlayerComponent>(Joined).Controlled = World.MakeRef(Hero);

    runtime::DisconnectPlayer(World, Ben);
    CHECK_FALSE(World.Get<gameplay::PlayerComponent>(Joined).Connected);
    CHECK(World.IsAlive(Hero));

    CHECK(runtime::JoinPlayer(World, {.Person = Ben, .Slot = 1u}) == Joined);
    const auto& Player = World.Get<gameplay::PlayerComponent>(Joined);
    CHECK(Player.Connected);
    CHECK(Player.Slot == 1u);
    CHECK(World.Resolve(Player.Controlled) == Hero);
    CHECK(CountPlayers(World) == 1u);
}

TEST_CASE("A saved player waits for the same person", "[runtime][player][save]") {
    world::World World;
    runtime::Runtime::RegisterEngineComponents(World);
    const world::EntityId HeroOfAnn = SpawnHero(World, "HeroOfAnn");
    const world::EntityId HeroOfBen = SpawnHero(World, "HeroOfBen");
    const std::array Saved{
        gameplay::SaveGameContents::Player{.Person = Ben, .Slot = 0u, .Controlled = World.GetUuid(HeroOfBen)},
        gameplay::SaveGameContents::Player{.Person = Ann, .Controlled = World.GetUuid(HeroOfAnn)},
    };

    runtime::RestorePlayers(World, Saved, runtime::ListLocalPersons(Ann));
    CHECK_FALSE(World.Get<gameplay::PlayerComponent>(runtime::FindPlayer(World, Ann)).Connected);

    const world::EntityId Joined = runtime::JoinPlayer(World, {.Person = Ann, .Slot = 0u});
    CHECK(World.Resolve(World.Get<gameplay::PlayerComponent>(Joined).Controlled) == HeroOfAnn);
    CHECK(World.TryGet<gameplay::PlayerRuntimeComponent>(Joined) == nullptr);
    const auto& Waiting = World.Get<gameplay::PlayerComponent>(runtime::FindPlayer(World, Ben));
    CHECK_FALSE(Waiting.Connected);
    CHECK(World.Resolve(Waiting.Controlled) == HeroOfBen);
}

TEST_CASE("A person whom the save does not know continues at the saved slot", "[runtime][player][save]") {
    world::World World;
    runtime::Runtime::RegisterEngineComponents(World);
    const world::EntityId Hero = SpawnHero(World, "Hero");
    const bool HasPerson = GENERATE(false, true);
    gameplay::SaveGameContents::Player Saved{.Slot = 0u, .Controlled = World.GetUuid(Hero)};
    if (HasPerson) {
        Saved.Person = Ben;
    }

    runtime::RestorePlayers(World, {&Saved, 1u}, runtime::ListLocalPersons(Ann));
    const world::EntityId Joined = runtime::JoinPlayer(World, {.Person = Ann, .Slot = 0u});
    CHECK(World.Resolve(World.Get<gameplay::PlayerComponent>(Joined).Controlled) == Hero);
    CHECK(CountPlayers(World) == 1u);
}
