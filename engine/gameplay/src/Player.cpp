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
            .Field("Person", &PlayerComponent::Person)
            .Describe("Who plays; the same on every machine, in every save and after joining again")
            .Field("Slot", &PlayerComponent::Slot)
            .Describe(
                "Input slot: 0 = this machine's keyboard, mouse and gamepad; others play with a gamepad of their own "
                "(LocalPlayersRequest) or through Runtime::SubmitPlayerInput; unset = plays on another machine"
            )
            .AtMost(static_cast<f64>(MaxPlayerSlots - 1))
            .Field("Connected", &PlayerComponent::Connected)
            .Describe("False while the person's machine is not in the game; what they steered waits for them")
            .Field("Controlled", &PlayerComponent::Controlled, core::Replicated{.DecidedBy = core::FieldDecider::Host})
            .Describe("Uuid of the entity this player steers now; unset = none")
            .Field(
                "InputContext",
                &PlayerComponent::InputContext,
                core::Replicated{.DecidedBy = core::FieldDecider::Owner}
            )
            .Describe(
                "input_bindings context this player's input is read in from the next tick on, e.g. on foot or driving"
            )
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

const core::TypeDescriptor& LocalPlayersRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<LocalPlayersRequest>(
            "Sets how many people play on this machine, each with their own gamepad (player 0 also has the keyboard "
            "and mouse); a new player joins like the first one"
        )
            .Field("Count", &LocalPlayersRequest::Count)
            .Describe("People playing on this machine")
            .Range(1.0, static_cast<f64>(MaxPlayerSlots))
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
    TargetWorld.RegisterRequest<LocalPlayersRequest>();
}

}  // namespace plana::gameplay
