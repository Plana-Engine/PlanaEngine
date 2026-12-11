#include "plana/gameplay/Player.h"

#include "plana/gameplay/PlayerSpawn.h"
#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& PlayerComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PlayerComponent>(
            "Player",
            "One person playing: their input slot and the entity they steer now (outlives that entity). The engine "
            "makes it when the player joins (runtime only)."
        )
            .MarkRuntimeOnly()
            .MarkRootOnly()
            .Field(
                "Slot",
                &PlayerComponent::Slot,
                core::FieldFlags::Default,
                "Input slot: 0 = this machine's keyboard, mouse and pad; others from Runtime::SubmitPlayerInput"
            )
            .AtMost(static_cast<f64>(MaxPlayerSlots - 1))
            .Field(
                "Controlled",
                &PlayerComponent::Controlled,
                core::FieldFlags::Default,
                "Uuid of the entity this player steers now; unset = none"
            )
            .Build();
    return Descriptor;
}

void RegisterPlayerComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<PlayerComponent>();
    TargetWorld.RegisterComponent<PlayerStartComponent>();
}

}  // namespace plana::gameplay
