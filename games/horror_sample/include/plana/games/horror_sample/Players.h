#pragma once

// Players: a joining player gets the horror character (first-person capsule, interactor, key ring) at a free
// PlayerStart, and the scene's first-person camera, which carries the flashlight, rides on it. Keyboard and pad drive
// it through the engine's player character input.

#include "plana/core/Result.h"

namespace plana::gameplay {
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

// Registers horror_sample.spawn_players (on join) and horror_sample.player_character_input (Input, while Playing).
[[nodiscard]] core::Result<void> RegisterPlayerSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
