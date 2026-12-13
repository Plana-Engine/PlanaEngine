#include "plana/games/horror_sample/Keys.h"

#include <algorithm>
#include <utility>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Messages.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using PickUpWorld = gameplay::GameWorld<
    world::Reads<gameplay::InteractionMessage, KeyPickupComponent>,
    world::Writes<KeyRingComponent, KeyPickedUpMessage>,
    world::Sends<world::SoundPlayRequest>>;

// Moves the key of every used pickup onto the ring of the character that used it, removes the pickup and tells the
// other systems (KeyPickedUpMessage).
void PickUpKeys(PickUpWorld& WorldRef) {
    for (const gameplay::InteractionMessage& Interaction : WorldRef.ReadMessages<gameplay::InteractionMessage>()) {
        const world::EntityId Item = WorldRef.Resolve(Interaction.Target);
        const auto* Pickup = WorldRef.TryGet<KeyPickupComponent>(Item);
        auto* Ring = WorldRef.TryGet<KeyRingComponent>(WorldRef.Resolve(Interaction.Interactor));
        if (Pickup == nullptr || Ring == nullptr) {
            continue;
        }
        AddKey(*Ring, Pickup->Key);
        WorldRef.WriteMessage(KeyPickedUpMessage{.Character = Interaction.Interactor, .Key = Pickup->Key});
        if (Pickup->PickUpSound.IsSet()) {
            WorldRef.SendRequest(
                world::SoundPlayRequest{.Sound = Pickup->PickUpSound, .Emitter = Interaction.Interactor}
            );
        }
        WorldRef.GetCommands().Despawn(Item);
    }
}

}  // namespace

const core::TypeDescriptor& KeyPickupComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<KeyPickupComponent>(
            "KeyPickup",
            "Horror sample item that gives its key to the character that uses it (interact), then disappears."
        )
            .Field("Key", &KeyPickupComponent::Key)
            .Field("PickUpSound", &KeyPickupComponent::PickUpSound)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& KeyRingComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<KeyRingComponent>(
            "KeyRing",
            "Horror sample keys a character carries, in pickup order; locked doors read it."
        )
            .Field("Keys", &KeyRingComponent::Keys)
            .Build();
    return Descriptor;
}

bool HasKey(const KeyRingComponent& Ring, core::StringId Key) {
    return std::ranges::contains(Ring.Keys, Key);
}

void AddKey(KeyRingComponent& Ring, core::StringId Key) {
    if (!HasKey(Ring, Key)) {
        Ring.Keys.push_back(Key);
    }
}

void RegisterKeyComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<KeyPickupComponent>();
    Components.RegisterComponent<KeyRingComponent>();
}

core::Result<void> RegisterKeySystems(gameplay::GameSystemRegistrar& Systems) {
    // PostPhysics, after the engine turned this tick's "interact" press into an InteractionMessage.
    world::SystemPlacement PickUp{};
    PickUp.Name = "horror_sample.pick_up_keys";
    PickUp.Stage = world::SystemStage::PostPhysics;
    PickUp.After = {"gameplay.interaction"};
    return Systems.AddInState<PickUpWorld>(HorrorState::Playing, std::move(PickUp), PickUpKeys);
}

}  // namespace plana::games::horror_sample
