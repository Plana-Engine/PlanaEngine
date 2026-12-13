#pragma once

// Flow: the round runs in Playing until the chaser catches the player (Caught, Chaser.h restarts the scene after a
// short pause) or the player reaches the exit zone past the loading-dock door (Escaped, which ends the round).
// Characters stop when the round leaves Playing, and the player steers only while Playing.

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

// Marks an exit: the entity's collider is a sensor (physics::SensorComponent), and a player character that comes into
// it escapes.
struct ExitZoneComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Registers HorrorState, ExitZoneComponent and the flow systems: horror_sample.reach_exit (writes
// PlayerEscapedMessage) and horror_sample.end_round (turns PlayerCaughtMessage / PlayerEscapedMessage into the state),
// both while Playing, and horror_sample.stop_characters (on leaving Playing).
void RegisterFlowComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterFlowSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
