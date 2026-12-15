#pragma once

// Chaser: it appears at the ChaserStart marker the first time the player picks up a key and never runs. It is two
// entities, like a player and their character: the body (prefabs::Chaser(): mesh, senses, navigation) and its AI
// controller (prefabs::ChaserController(): ChaserComponent and the behavior), whose
// ai::AiControllerComponent::Controlled names the body. The behavior file (game://behaviors/chaser.behavior.json) moves
// the controller between three states on what the body perceives, and horror_sample.steer_chaser walks the body there
// on the navigation mesh:
//   patrol: from the nearest ChaserPatrolPoint marker on along their Next links, at PatrolSpeedMps
//   chase:  to where it last saw a player character, at ChaseSpeedMps; 8 s without sight it searches
//   search: to where it last saw or heard something, at PatrolSpeedMps; 15 s later it patrols again
// It opens the unlocked doors in its way (Doors.h) and the wardrobe it saw the player hide in (Hiding.h). Seeing the
// player within CatchDistanceM, it catches them and the round goes to HorrorState::Caught.

#include "plana/core/AssetPath.h"
#include "plana/core/GameTimer.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

// Where the chaser appears (an empty marker in the scene).
struct ChaserStartComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One stop of the chaser's patrol (a marker in the scene) and the stop it walks to next.
struct ChaserPatrolPointComponent {
    world::EntityRef Next{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// On the chaser's AI controller.
struct ChaserComponent {
    f32 PatrolSpeedMps = 1.2f;
    f32 ChaseSpeedMps = 1.9f;
    // Horizontal distance at which it catches the player.
    f32 CatchDistanceM = 1.2f;
    // How long the caught screen holds before the round restarts; it counts only once the player is caught.
    core::GameTimer RestartTimer{.DurationSec = 2.0f};
    // Live state: the patrol stop it walks to, and where it last saw or heard something.
    world::EntityRef PatrolStop{};
    core::WorldPosition64 LastKnownPosition{0.0, 0.0, 0.0};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The behavior file's states (game://behaviors/chaser.behavior.json).
enum class ChaserState : u8 {
    Patrol,
    Chase,
    Search,
};
// The state named State in the behavior file; Patrol for an empty or unknown name (before the first tick).
[[nodiscard]] ChaserState ChaserStateOf(core::StringId State);

// How fast the chaser walks in State.
[[nodiscard]] f32 ChaserSpeedMps(const ChaserComponent& Chaser, ChaserState State);

// Whether a chaser at ChaserPosition catches a player at PlayerPosition: it sees them (SeesPlayer) within
// CatchDistanceM (horizontal), so a player behind a wall or a shut wardrobe door is safe however close.
[[nodiscard]] bool IsCatching(
    const ChaserComponent& Chaser,
    const core::WorldPosition64& ChaserPosition,
    const core::WorldPosition64& PlayerPosition,
    bool SeesPlayer
);

// Registers the chaser components and its systems: horror_sample.chaser_appears (on the first KeyPickedUpMessage),
// horror_sample.steer_chaser, horror_sample.chaser_opens_doors and horror_sample.catch (writes PlayerCaughtMessage),
// all while Playing, and horror_sample.restart_after_catch (Caught).
void RegisterChaserComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterChaserSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
