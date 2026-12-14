#include "PlayerJoin.h"

#include <format>

#include "RuntimeWriteKey.h"
#include "plana/core/Assert.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

[[nodiscard]] world::EntityId FindPlayer(const world::World& TargetWorld, u32 Slot) {
    world::EntityId Existing{};
    TargetWorld.Each<gameplay::PlayerComponent>([&](world::EntityId Entity, const gameplay::PlayerComponent& Player) {
        if (!Existing.IsValid() && Player.Slot == Slot) {
            Existing = Entity;
        }
    });
    return Existing;
}

// The Player entity of Slot, controlling nothing yet.
[[nodiscard]] world::EntityId SpawnPlayer(world::World& TargetWorld, u32 Slot) {
    // The slot names the Player's Uuid, so every run, replay and peer gives a slot's Player the same one.
    const world::EntityId Entity = TargetWorld.SpawnAtRuntime(
        RuntimeWrite,
        std::format("PlayerSlot{}", Slot),
        core::Uuid::FromName(std::format("plana://player_slot/{}", Slot))
    );
    PLANA_VERIFY(Entity.IsValid(), "another entity holds player slot {}'s Uuid", Slot);
    if (Entity.IsValid()) {
        TargetWorld.AddOrReplace<gameplay::PlayerComponent>(Entity) = gameplay::PlayerComponent{.Slot = Slot};
    }
    return Entity;
}

}  // namespace

world::EntityId JoinPlayer(world::World& TargetWorld, u32 Slot) {
    PLANA_VERIFY(Slot < gameplay::MaxPlayerSlots, "JoinPlayer: slot {} is below MaxPlayerSlots", Slot);
    if (const world::EntityId Existing = FindPlayer(TargetWorld, Slot); Existing.IsValid()) {
        return Existing;
    }
    const world::EntityId Entity = SpawnPlayer(TargetWorld, Slot);
    if (!Entity.IsValid()) {
        return Entity;
    }
    auto* Joined = TargetWorld.TryGetResource<gameplay::JoinedPlayers>();
    if (Joined == nullptr) {
        TargetWorld.SetResource(gameplay::JoinedPlayers{});
        Joined = TargetWorld.TryGetResource<gameplay::JoinedPlayers>();
    }
    Joined->Players.push_back(TargetWorld.MakeRef(Entity));
    return Entity;
}

world::EntityId RestorePlayer(world::World& TargetWorld, u32 Slot, world::EntityRef Controlled) {
    PLANA_VERIFY(Slot < gameplay::MaxPlayerSlots, "RestorePlayer: slot {} is below MaxPlayerSlots", Slot);
    world::EntityId Entity = FindPlayer(TargetWorld, Slot);
    if (!Entity.IsValid()) {
        Entity = SpawnPlayer(TargetWorld, Slot);
    }
    if (auto* const Player = TargetWorld.TryGet<gameplay::PlayerComponent>(Entity); Player != nullptr) {
        Player->Controlled = Controlled;
    }
    return Entity;
}

}  // namespace plana::runtime
