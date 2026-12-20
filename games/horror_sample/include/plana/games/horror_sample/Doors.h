#pragma once

// Doors: hinged doors with explicit "open" and "close" interaction affordances, shared by player look-and-interact and
// the chaser's gameplay::InteractRequest; the chaser hears a door used (including a locked handle rattle) up to
// NoiseRangeM away. A door is a kinematic mover (gameplay::KinematicMoverComponent) whose origin sits on its hinge;
// opening turns it by OpenAngleDeg about its up axis, swinging its local -Z side away. A door with a RequiredKey stays
// shut until the user carries that key (Keys.h); once opened with it, it stays unlocked.

#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/world/EntityRef.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

struct KeyRingComponent;

inline constexpr core::StringId OpenDoorAction = "open"_id;
inline constexpr core::StringId CloseDoorAction = "close"_id;

enum class DoorActionResult : u8 {
    Opened,
    Closed,
    Locked,
    Ignored,
};

struct DoorComponent {
    core::StringId RequiredKey;
    core::Degrees OpenAngleDeg{100.0f};
    core::SoundCuePath OpenSound;
    core::SoundCuePath CloseSound;
    core::SoundCuePath LockedSound;
    f32 NoiseRangeM = 10.0f;

    bool Unlocked = false;
    bool Open = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] bool CanOperateDoor(const DoorComponent& Door, const KeyRingComponent& Ring);

[[nodiscard]] DoorActionResult ApplyDoorAction(
    DoorComponent& Door,
    core::StringId Action,
    const KeyRingComponent& Ring
);

void SyncDoorAffordances(gameplay::InteractableComponent& Interactable, const DoorComponent& Door);

// The move that takes Door to its pose: turned by OpenAngleDeg while Open, at rest otherwise.
[[nodiscard]] gameplay::MoverMoveRequest DoorMove(world::EntityRef Door, const DoorComponent& State);

void RegisterDoorComponents(gameplay::GameComponentRegistrar& Components);
void RegisterDoorSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
