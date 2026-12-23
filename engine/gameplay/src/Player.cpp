#include "plana/gameplay/Player.h"

#include "GameplayWriteKey.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& PlayerComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PlayerComponent>(
            "One person playing: their input slot and the entity they steer now (outlives that entity). The engine "
            "makes it when the player joins (runtime only)."
        )
            .MarkRuntimeOnly()
            .MarkRootOnly()
            .Field("Slot", &PlayerComponent::Slot)
            .Describe("Input slot: 0 = this machine's keyboard, mouse and pad; others from Runtime::SubmitPlayerInput")
            .AtMost(static_cast<f64>(MaxPlayerSlots - 1))
            .Field("Controlled", &PlayerComponent::Controlled)
            .Describe("Uuid of the entity this player steers now; unset = none")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PlayerRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PlayerRuntimeComponent>("What the engine tracks about a player (runtime only)")
            .Field("Joining", &PlayerRuntimeComponent::Joining)
            .Describe("True from the join until the game's player-joined systems ran for this player")
            .Build();
    return Descriptor;
}

void BeginPlayerJoin(world::World& TargetWorld, world::EntityId Player) {
    if (auto* const Runtime = TargetWorld.TryGetOrAddRuntime<PlayerRuntimeComponent>(GameplayWrite, Player)) {
        Runtime->Joining = true;
    }
}

void RegisterPlayerComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<PlayerComponent>();
    TargetWorld.RegisterComponent<PlayerRuntimeComponent>();
    TargetWorld.RegisterComponent<PlayerStartComponent>();
}

}  // namespace plana::gameplay
