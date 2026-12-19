#include "plana/games/horror_sample/Keys.h"

#include <algorithm>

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

void PickUpKeys(PickUpWorld& World) {
    for (const gameplay::InteractionMessage& Interaction : World.ReadMessages<gameplay::InteractionMessage>()) {
        if (Interaction.Action != TakeKeyAction) {
            continue;
        }
        const world::EntityId Item = World.Resolve(Interaction.Target);
        const auto* Pickup = World.TryGet<KeyPickupComponent>(Item);
        auto* Ring = World.TryGet<KeyRingComponent>(Interaction.Interactor);
        if (Pickup == nullptr || Ring == nullptr) {
            continue;
        }
        AddKey(*Ring, Pickup->Key);
        World.WriteMessage(KeyPickedUpMessage{.Character = Interaction.Interactor, .Key = Pickup->Key});
        if (Pickup->PickUpSound.IsSet()) {
            World.SendRequest(world::SoundPlayRequest{.Cue = Pickup->PickUpSound, .Emitter = Interaction.Interactor});
        }
        World.GetCommands().Despawn(Item);
    }
}

}  // namespace

const core::TypeDescriptor& KeyPickupComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<KeyPickupComponent>(
                                                       "KeyPickup",
                                                       "Horror sample item that gives its key to the character that "
                                                       "completes its take affordance, then disappears."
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

void RegisterKeySystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.pick_up_keys",
         .Stage = world::SystemStage::PostPhysics,
         .After = {"gameplay.interaction"}},
        PickUpKeys
    );
}

}  // namespace plana::games::horror_sample
