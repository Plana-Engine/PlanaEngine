#pragma once

// Flow: the scene opens on the title (Title) until a player presses "interact"; the round then runs in Playing until
// the chaser catches the player (Caught, Chaser.h starts the round again after a short pause) or the player reaches
// the exit zone past the loading-dock door (Escaped, back to the title after a pause). Characters stop when the round
// leaves Playing, and the player steers and uses things only while Playing.

#include "plana/core/GameTimer.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

enum class HorrorState : u8 {
    Title,
    Playing,
    Caught,
    Escaped,
};

// Marks an exit: the entity's collider is a sensor (physics::SensorComponent), and a player character that comes into
// it escapes.
struct ExitZoneComponent {
    // How long the escaped screen holds before the title comes back; it counts only once the player escaped.
    core::GameTimer TitleTimer{.DurationSec = 4.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Registers HorrorState, ExitZoneComponent and the flow systems: horror_sample.reach_exit (writes
// PlayerEscapedMessage) and horror_sample.end_round (turns PlayerCaughtMessage / PlayerEscapedMessage into the state),
// both while Playing, horror_sample.stop_characters (on leaving Playing), horror_sample.start_round (Title) and
// horror_sample.return_to_title (Escaped).
void RegisterFlowComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterFlowSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
