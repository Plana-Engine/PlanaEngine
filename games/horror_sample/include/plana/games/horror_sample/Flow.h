#pragma once

// Flow: the scene opens on the title (Title) until a player presses "interact"; the round then runs in Playing until
// the chaser catches the player (Caught; after a short pause Chaser.h loads the last checkpoint, Checkpoints.h, or
// starts the round again) or the player reaches the exit zone past the loading-dock door (Escaped, back to the title
// after a pause). Characters stop when the round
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

struct ExitZoneComponent {
    core::GameTimer TitleTimer{.DurationSec = 4.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterFlowComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterFlowSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
