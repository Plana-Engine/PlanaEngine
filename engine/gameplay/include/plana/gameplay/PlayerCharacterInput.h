#pragma once

#include "plana/gameplay/GameModule.h"
#include "plana/physics/CharacterComponents.h"

namespace plana::gameplay {

using PlayerCharacterInputWorld = GameWorld<Reads<>, Writes<physics::CharacterControllerComponent>>;

// The usual on-foot player controls, for a game to register as its own Input-stage system (the engine never writes a
// character's inputs: AGENTS.md rule `write-owner`). Every enabled CharacterControllerComponent with PlayerControlled
// takes this tick's "move" axis as MoveInput and the "sprint", "crouch" and "jump" actions as the *Held flags; a
// "jump" press also sends a physics::CharacterJumpRequest.
//   Systems.Add<gameplay::PlayerCharacterInputWorld>(
//       {.Name = "my_game.player_character_input", .Stage = gameplay::GameSystemStage::Input},
//       gameplay::ApplyPlayerCharacterInput, OutError);
// A game with other controls (vehicles, menus, AI) writes the fields from its own system instead.
void ApplyPlayerCharacterInput(PlayerCharacterInputWorld& World);

}  // namespace plana::gameplay
