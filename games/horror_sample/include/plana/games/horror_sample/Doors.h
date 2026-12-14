#pragma once

// Doors: hinged doors the player opens and closes by looking at them and pressing "interact", and the chaser opens when
// one stands in its way (DoorBlocksChaserMessage); the chaser hears a door used up to NoiseRangeM away. A door is a
// kinematic mover (gameplay::KinematicMoverComponent) whose origin sits on its hinge; opening turns it by OpenAngleDeg
// about its up axis, swinging its local -Z side away. A door with a RequiredKey stays shut until the user carries that
// key (Keys.h); once opened with it, it stays unlocked.

#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

struct KeyRingComponent;

struct DoorComponent {
    // The key that unlocks it ("office_key"); empty = never locked.
    core::StringId RequiredKey;
    // How far it swings open about its hinge.
    core::Degrees OpenAngleDeg{100.0f};
    // Played at the door when it opens, closes, or refuses a user without its key.
    core::SoundCuePath OpenSound;
    core::SoundCuePath CloseSound;
    core::SoundCuePath LockedSound;
    // How far the chaser hears the door used (ai::NoiseRequest).
    f32 NoiseRangeM = 10.0f;

    // Live state: opened once with its key, and open now.
    bool Unlocked = false;
    bool Open = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Whether a user carrying Ring may open or close Door.
[[nodiscard]] bool CanOperateDoor(const DoorComponent& Door, const KeyRingComponent& Ring);

// What using the door does: flips Open and, the first time a locked door opens, sets Unlocked. Returns false (and
// changes nothing) when CanOperateDoor refuses.
[[nodiscard]] bool OperateDoor(DoorComponent& Door, const KeyRingComponent& Ring);

// Registers DoorComponent and the horror_sample.use_doors system (PostPhysics, after gameplay.interaction, while
// Playing).
void RegisterDoorComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterDoorSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
