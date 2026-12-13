#pragma once

// Flow: the round runs in Playing until the chaser catches the player (Caught, Chaser.h restarts the scene after a
// short pause) or the player reaches the exit zone past the loading-dock door (Escaped, which ends the round).
// Characters stop when the round leaves Playing, and the player steers only while Playing.

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

enum class HorrorState : u8 {
    Playing,
    Caught,
    Escaped,
};

// The box (around the entity, axis aligned, of half size HalfExtentsM) the player escapes into.
struct ExitZoneComponent {
    core::Vec3 HalfExtentsM{1.0f, 1.5f, 1.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Whether Position lies in the exit zone at Center.
[[nodiscard]] bool IsInExitZone(
    const ExitZoneComponent& Zone,
    const core::WorldPosition64& Center,
    const core::WorldPosition64& Position
);

// Registers HorrorState, ExitZoneComponent and the flow systems: horror_sample.reach_exit (Playing) and
// horror_sample.stop_characters (on leaving Playing).
void RegisterFlowComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterFlowSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
