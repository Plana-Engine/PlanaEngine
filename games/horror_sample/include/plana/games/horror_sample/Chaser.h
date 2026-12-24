#pragma once

// Chaser: it appears at the ChaserStart marker the first time the player picks up a key and never runs. If the marker
// has a world::SequencePlayerComponent (the reveal cutscene), it plays from the start then; the cutscene locks the
// player's input and the chaser stands still until it ends. A loaded checkpoint does not play it again (the chaser is
// saved). It is two entities, like a player and their character: the body (prefabs::Chaser(): mesh, senses,
// navigation) and its AI controller (prefabs::ChaserController(): ChaserComponent and the behavior), whose
// ai::AiControllerComponent::Controlled names the body. The behavior file (game://behaviors/chaser.behavior.json) moves
// the controller between three states on what the body perceives, and horror_sample.steer_chaser walks the body there
// on the navigation mesh:
//   patrol: from the nearest ChaserPatrolPoint marker on along their Next links, at PatrolSpeedMps
//   chase:  to where it last saw a player character, at ChaseSpeedMps; 8 s without sight it searches
//   search: to where it last saw or heard something, then to SearchSpotPosition()'s four spots around it in turn,
//           at PatrolSpeedMps; 15 s later it patrols again
// It opens the unlocked doors in its way (Doors.h) and the wardrobe it saw the player hide in (Hiding.h). Seeing the
// player within CatchDistanceM, it catches them and the round goes to HorrorState::Caught.

#include "plana/core/AssetPath.h"
#include "plana/core/GameTimer.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/navigation/Navigation.h"
#include "plana/world/EntityRef.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

struct ChaserStartComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ChaserPatrolPointComponent {
    world::EntityRef Next{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ChaserComponent {
    f32 PatrolSpeedMps = 1.2f;
    f32 ChaseSpeedMps = 1.9f;
    f32 CatchDistanceM = 1.2f;
    f32 SearchSpotDistanceM = 2.0f;
    f64 ChaseRetargetM = 0.5;
    f64 RetargetM = 0.05;
    f64 DoorReachM = 1.0;
    f64 DoorHandleHeightM = 1.0;
    core::GameTimer RestartTimer{.DurationSec = 2.0f};
    world::EntityRef PatrolStop{};
    core::WorldPosition64 LastKnownPosition{0.0, 0.0, 0.0};
    // Searching: the spot walked to now (0 = LastKnownPosition, then 1-4 around it, again from 1).
    u32 SearchSpot = 0;
    // Stands still until the reveal cutscene ends; not saved, so a loaded chaser moves at once.
    bool WaitsForReveal = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class ChaserState : u8 {
    Patrol,
    Chase,
    Search,
};
[[nodiscard]] ChaserState ChaserStateOf(core::StringId State);

[[nodiscard]] f32 ChaserSpeedMps(const ChaserComponent& Chaser, ChaserState State);

// Where a search walks: spot 0 is LastKnownPosition, spots 1-4 are SearchSpotDistanceM away from it to the
// forward (-Z), right, back and left; later spots go round again.
[[nodiscard]] core::WorldPosition64 SearchSpotPosition(const ChaserComponent& Chaser, u32 Spot);

// The search spot to walk to after this tick: 0 outside a search, the next spot once the walk to Spot arrived.
[[nodiscard]] u32 NextSearchSpot(ChaserState State, u32 Spot, bool ArrivedAtSpot);

// True once a walk whose destination is within Chaser.RetargetM of Place has ended, arrived or not.
[[nodiscard]] bool HasWalkEndedAt(
    const ChaserComponent& Chaser,
    const navigation::NavigationAgentRuntimeComponent* Walk,
    const core::WorldPosition64& Place
);

[[nodiscard]] bool IsCatching(
    const ChaserComponent& Chaser,
    const core::WorldPosition64& ChaserPosition,
    const core::WorldPosition64& PlayerPosition,
    bool SeesPlayer
);

void RegisterChaserComponents(gameplay::GameComponentRegistrar& Components);
void RegisterChaserSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
