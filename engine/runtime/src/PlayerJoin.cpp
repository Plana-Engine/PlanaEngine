#include "PlayerJoin.h"

#include <format>

#include "RuntimeWriteKey.h"
#include "plana/core/Assert.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/world/World.h"

namespace plana::runtime {

world::EntityId JoinPlayer(world::World& TargetWorld, u32 Slot) {
    PLANA_VERIFY(Slot < gameplay::MaxPlayerSlots, "JoinPlayer: slot {} is below MaxPlayerSlots", Slot);
    world::EntityId Existing{};
    TargetWorld.Each<gameplay::PlayerComponent>([&](world::EntityId Entity, const gameplay::PlayerComponent& Player) {
        if (!Existing.IsValid() && Player.Slot == Slot) {
            Existing = Entity;
        }
    });
    if (Existing.IsValid()) {
        return Existing;
    }
    // The slot names the Player's Uuid, so every run, replay and peer gives a slot's Player the same one.
    const world::EntityId Entity = TargetWorld.SpawnAtRuntime(
        RuntimeWrite,
        std::format("PlayerSlot{}", Slot),
        core::Uuid::FromName(std::format("plana://player_slot/{}", Slot))
    );
    PLANA_VERIFY(Entity.IsValid(), "JoinPlayer: another entity holds player slot {}'s Uuid", Slot);
    if (!Entity.IsValid()) {
        return Entity;
    }
    TargetWorld.AddOrReplace<gameplay::PlayerComponent>(Entity) = gameplay::PlayerComponent{.Slot = Slot};
    auto* Joined = TargetWorld.TryGetResource<gameplay::JoinedPlayers>();
    if (Joined == nullptr) {
        TargetWorld.SetResource(gameplay::JoinedPlayers{});
        Joined = TargetWorld.TryGetResource<gameplay::JoinedPlayers>();
    }
    Joined->Players.push_back(TargetWorld.MakeRef(Entity));
    return Entity;
}

}  // namespace plana::runtime
