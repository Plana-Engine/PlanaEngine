#pragma once

// Hiding: a wardrobe is a hiding spot, a sensor box (physics::SensorComponent) filling its inside, with a door
// (Doors.h). A player inside with the door shut is out of the chaser's sight, and the chaser catches only what it sees
// (Chaser.h), so it walks past. But a chaser that saw the player inside remembers the spot: while it chases or
// searches and stands within OpenReachM of it, it opens the door (DoorBlocksChaserMessage), sees the player and
// catches them. Until it sees them, it hunts in front of the spot (its LastKnownPosition), out of the door's swing, and
// once the door is open it steps toward the inside. The
// spot faces out through its door (its local -Z). It forgets once nobody is inside.

#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/games/horror_sample/Chaser.h"
#include "plana/world/EntityRef.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

struct HidingSpotComponent {
    // The wardrobe's door.
    world::EntityRef Door{};
    // Horizontal distance from the spot within which a chaser that saw the player inside opens the door.
    f32 OpenReachM = 2.2f;
    // How far in front of the spot, out through its door, that chaser walks to: past the reach of the door's swing.
    f32 FrontM = 1.8f;
    // Live state: the chaser (its AI controller) that saw a player inside, until nobody is.
    world::EntityRef SeenInsideBy{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Whether a chaser that saw a player inside Spot opens its door: it hunts (chases or searches) and stands within
// OpenReachM (DistanceM, horizontal).
[[nodiscard]] bool OpensHidingSpot(const HidingSpotComponent& Spot, ChaserState State, f64 DistanceM);

// Registers HidingSpotComponent and horror_sample.search_hiding_spots (PrePhysics, while Playing).
void RegisterHidingComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterHidingSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
