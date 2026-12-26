#include "PlayerJoin.h"

#include <algorithm>
#include <format>
#include <optional>
#include <string>

#include "RuntimeWriteKey.h"
#include "plana/core/Assert.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"
#include "plana/world/Replication.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

[[nodiscard]] std::string PlayerName(const JoiningPlayer& Joining) {
    return Joining.Slot ? std::format("PlayerSlot{}", *Joining.Slot)
                        : std::format("RemotePlayer-{}", Joining.Person.ToString().substr(0, 8));
}

[[nodiscard]] world::EntityId SpawnPlayer(world::World& TargetWorld, const JoiningPlayer& Joining) {
    const world::EntityId Entity = TargetWorld.SpawnAtRuntime(
        RuntimeWrite,
        PlayerName(Joining),
        core::Uuid::FromName(std::format("plana://player/{}", Joining.Person.ToString()))
    );
    PLANA_VERIFY(Entity.IsValid(), "another entity holds the Uuid of player {}", Joining.Person.ToString());
    if (Entity.IsValid()) {
        TargetWorld.AddOrReplace<gameplay::PlayerComponent>(Entity) =
            gameplay::PlayerComponent{.Person = Joining.Person, .Connected = false};
        TargetWorld.AddOrReplace<world::ReplicatedComponent>(Entity);
    }
    return Entity;
}

}  // namespace

LocalPersonList ListLocalPersons(const core::PersonId& Owner) {
    LocalPersonList Persons;
    Persons[0] = Owner;
    for (u32 Slot = 1; Slot < gameplay::MaxPlayerSlots; ++Slot) {
        Persons[Slot].Value = core::Uuid::FromName(std::format("plana://person/{}/guest/{}", Owner.ToString(), Slot));
    }
    return Persons;
}

world::EntityId FindPlayer(const world::World& TargetWorld, const core::PersonId& Person) {
    return TargetWorld.Find<gameplay::PlayerComponent>([&](world::EntityId, const gameplay::PlayerComponent& Player) {
        return Player.Person == Person;
    });
}

world::EntityId JoinPlayer(world::World& TargetWorld, const JoiningPlayer& Joining) {
    PLANA_VERIFY(
        !Joining.Slot || *Joining.Slot < gameplay::MaxPlayerSlots,
        "JoinPlayer: slot {} is below MaxPlayerSlots",
        *Joining.Slot
    );
    world::EntityId Entity = FindPlayer(TargetWorld, Joining.Person);
    if (!Entity.IsValid()) {
        Entity = SpawnPlayer(TargetWorld, Joining);
    }
    auto* const Player = TargetWorld.TryGet<gameplay::PlayerComponent>(Entity);
    if (Player == nullptr || Player->Connected) {
        return Entity;
    }
    Player->Connected = true;
    Player->Slot = Joining.Slot;
    const bool HasNothingToSteer = !TargetWorld.Resolve(Player->Controlled).IsValid();
    if (auto* const Name = TargetWorld.TryGet<world::NameComponent>(Entity)) {
        Name->Name = PlayerName(Joining);
    }
    if (HasNothingToSteer && TargetWorld.IsHost()) {
        gameplay::BeginPlayerJoin(TargetWorld, Entity);
    }
    return Entity;
}

void DisconnectPlayer(world::World& TargetWorld, const core::PersonId& Person) {
    const world::EntityId Entity = FindPlayer(TargetWorld, Person);
    if (auto* const Player = TargetWorld.TryGet<gameplay::PlayerComponent>(Entity); Player != nullptr) {
        Player->Connected = false;
        Player->Slot.reset();
    }
}

void RemovePlayer(world::World& TargetWorld, u32 Slot) {
    const world::EntityId Entity =
        TargetWorld.Find<gameplay::PlayerComponent>([&](world::EntityId, const gameplay::PlayerComponent& Player) {
            return Player.Slot == Slot;
        });
    if (Entity.IsValid()) {
        TargetWorld.Despawn(Entity);
    }
}

void RestorePlayers(
    world::World& TargetWorld,
    std::span<const gameplay::SaveGameContents::Player> Saved,
    const LocalPersonList& LocalPersons
) {
    const auto IsSaved = [Saved](const core::PersonId& Person) {
        return std::ranges::any_of(Saved, [&Person](const gameplay::SaveGameContents::Player& Player) {
            return Player.Person == Person;
        });
    };
    for (const gameplay::SaveGameContents::Player& Player : Saved) {
        std::optional<core::PersonId> Person = Player.Person;
        if (Player.Slot && (!Person || !IsSaved(LocalPersons[*Player.Slot]))) {
            Person = LocalPersons[*Player.Slot];
        }
        if (!Person) {
            continue;  // reading the save refuses it
        }
        world::EntityId Entity = FindPlayer(TargetWorld, *Person);
        if (!Entity.IsValid()) {
            Entity = SpawnPlayer(TargetWorld, JoiningPlayer{.Person = *Person, .Slot = Player.Slot});
        }
        if (auto* const Restored = TargetWorld.TryGet<gameplay::PlayerComponent>(Entity); Restored != nullptr) {
            Restored->Controlled = world::EntityRef{.Id = Player.Controlled};
        }
    }
}

}  // namespace plana::runtime
