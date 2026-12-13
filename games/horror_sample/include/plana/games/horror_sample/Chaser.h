#pragma once

// Chaser (temporary, until NPC AI): it appears at the ChaserStart marker the first time the player picks up a key and
// walks straight at the nearest player character, never running. Within CatchDistanceM it catches the player and the
// round goes to HorrorState::Caught. It has no path finding yet, so walls and closed doors stop it.

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

// Where the chaser appears (an empty marker in the scene).
struct ChaserStartComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ChaserComponent {
    f32 WalkSpeedMps = 1.9f;
    // Horizontal distance at which it catches the player.
    f32 CatchDistanceM = 1.2f;
    // How long the caught screen holds before the round restarts.
    f32 RestartDelaySec = 2.0f;

    // Live state: time since the catch.
    f32 SinceCatchSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The yaw (core::YawOf convention) that faces From toward To on the ground.
[[nodiscard]] core::Radians YawToward(const core::WorldPosition64& From, const core::WorldPosition64& To);
// Whether a chaser at Chaser catches a player at Player (horizontal distance).
[[nodiscard]] bool IsCatching(
    const ChaserComponent& Chaser,
    const core::WorldPosition64& ChaserPosition,
    const core::WorldPosition64& PlayerPosition
);
// Adds DeltaSec to the time since the catch; true once the restart delay has passed.
[[nodiscard]] bool AdvanceRestartTimer(ChaserComponent& Chaser, f32 DeltaSec);

// Registers the chaser components and its systems: horror_sample.chaser_appears, horror_sample.chase and
// horror_sample.catch (all while Playing).
void RegisterChaserComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterChaserSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
