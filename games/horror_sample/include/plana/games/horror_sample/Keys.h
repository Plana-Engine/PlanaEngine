#pragma once

// Keys: items the player picks up (the office key, the access card) and the key ring that holds them. Looking at a
// KeyPickup and pressing "interact" (gameplay::InteractionMessage) moves its key onto the interactor's KeyRing and
// removes the item; doors (Doors.h) read the ring.

#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

// An item lying in the level that gives Key when the player uses it (beside an InteractableComponent and a Collider).
struct KeyPickupComponent {
    // The key it gives ("office_key"); doors name the same key in DoorComponent::RequiredKey.
    core::StringId Key;
    // Played at the character that picks it up.
    core::SoundCuePath PickUpSound;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The keys the player character carries, in the order they were picked up.
struct KeyRingComponent {
    std::vector<core::StringId> Keys;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Whether Ring holds Key.
[[nodiscard]] bool HasKey(const KeyRingComponent& Ring, core::StringId Key);
// Puts Key on Ring; a key already there is not added twice.
void AddKey(KeyRingComponent& Ring, core::StringId Key);

// Registers the key components and the horror_sample.pick_up_keys system (PostPhysics, after gameplay.interaction,
// while Playing).
void RegisterKeyComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterKeySystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
