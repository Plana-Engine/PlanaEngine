#include "plana/games/horror_sample/Keys.h"

#include <algorithm>
#include <utility>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using PickUpWorld = gameplay::
    GameWorld<world::Reads<gameplay::InteractionMessage, KeyPickupComponent>, world::Writes<KeyRingComponent>>;

// Moves the key of every used pickup onto the ring of the character that used it and removes the pickup.
void PickUpKeys(PickUpWorld& WorldRef) {
    for (const gameplay::InteractionMessage& Interaction : WorldRef.ReadMessages<gameplay::InteractionMessage>()) {
        const world::EntityId Item = WorldRef.Resolve(Interaction.Target);
        const auto* Pickup = WorldRef.TryGet<KeyPickupComponent>(Item);
        auto* Ring = WorldRef.TryGet<KeyRingComponent>(WorldRef.Resolve(Interaction.Interactor));
        if (Pickup == nullptr || Ring == nullptr) {
            continue;
        }
        AddKey(*Ring, Pickup->Key);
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

bool AddKey(KeyRingComponent& Ring, core::StringId Key) {
    if (HasKey(Ring, Key)) {
        return false;
    }
    Ring.Keys.push_back(Key);
    return true;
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
    return Systems.Add<PickUpWorld>(std::move(PickUp), PickUpKeys);
}

}  // namespace plana::games::horror_sample
