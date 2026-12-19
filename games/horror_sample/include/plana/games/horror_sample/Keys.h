#pragma once

// Keys: items the player picks up (the office key, the access card) and the key ring that holds them. Completing the
// single-use "take" affordance on a KeyPickup (gameplay::InteractionMessage) moves its key onto the interactor's
// KeyRing and removes the item; doors (Doors.h) read the ring.

#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

inline constexpr core::StringId TakeKeyAction = "take"_id;

struct KeyPickupComponent {
    core::StringId Key;
    core::SoundCuePath PickUpSound;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct KeyRingComponent {
    std::vector<core::StringId> Keys;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] bool HasKey(const KeyRingComponent& Ring, core::StringId Key);
void AddKey(KeyRingComponent& Ring, core::StringId Key);

void RegisterKeyComponents(gameplay::GameComponentRegistrar& Components);
void RegisterKeySystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
