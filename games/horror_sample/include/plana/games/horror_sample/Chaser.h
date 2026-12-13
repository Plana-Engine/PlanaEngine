#pragma once

// Chaser (temporary, until NPC AI): it appears at the ChaserStart marker the first time the player picks up a key and
// walks straight at the nearest player character, never running. Within CatchDistanceM it catches the player and the
// round goes to HorrorState::Caught. It has no path finding yet, so walls and closed doors stop it.

#include <string_view>

#include "plana/core/AssetPath.h"
#include "plana/core/GameTimer.h"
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
    // How long the caught screen holds before the round restarts; it counts only once the player is caught.
    core::GameTimer RestartTimer{.DurationSec = 2.0f};
    // Played at the chaser on each footstep its walk animation marks (the locomotion graph's Footstep notifies).
    core::SoundPath FootstepSound;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The yaw (core::YawOf convention) that faces From toward To on the ground.
[[nodiscard]] core::Radians YawToward(const core::WorldPosition64& From, const core::WorldPosition64& To);
// Whether an animation notify (anim::AnimationNotifyMessage::EventName) is a foot touching down.
[[nodiscard]] bool IsFootstep(std::string_view EventName);
// Whether a chaser at Chaser catches a player at Player (horizontal distance).
[[nodiscard]] bool IsCatching(
    const ChaserComponent& Chaser,
    const core::WorldPosition64& ChaserPosition,
    const core::WorldPosition64& PlayerPosition
);

// Registers the chaser components and its systems: horror_sample.chaser_appears (on the first KeyPickedUpMessage),
// horror_sample.chase, horror_sample.chaser_footsteps and horror_sample.catch (writes PlayerCaughtMessage), all while
// Playing, and
// horror_sample.restart_after_catch (Caught).
void RegisterChaserComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterChaserSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
