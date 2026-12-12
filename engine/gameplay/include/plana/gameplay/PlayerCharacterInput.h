#pragma once

#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/CharacterComponents.h"

namespace plana::gameplay {

using PlayerCharacterInputWorld = GameWorld<
    world::Reads<
        PlayerInputs,
        PlayerComponent,
        physics::CharacterControllerComponent,
        physics::CharacterControllerRuntimeComponent,
        ThirdPersonCameraComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraComponent,
        FirstPersonCameraRuntimeComponent>,
    world::Writes<physics::CharacterMoveInputComponent>,
    world::Sends<physics::CharacterJumpRequest>>;

// The usual on-foot player controls, for a game to register as its own Input-stage system (the engine never writes a
// character's inputs: AGENTS.md rule `write-owner`). The enabled CharacterControllerComponent each PlayerComponent
// controls has its CharacterMoveInputComponent take that player's "move" axis this tick as MoveInput and the
// "crouch" action as Crouch, and MoveSpeedMps becomes the character's CrouchSpeedMps while it uses the crouching
// capsule, else its SprintSpeedMps while "sprint" is held, else its WalkSpeedMps. A "jump" press sends a
// physics::CharacterJumpRequest. ReferenceYawRad takes the look yaw of the enabled camera rig (ThirdPersonCamera or
// FirstPersonCamera) whose Target is the character, so "forward" is where the camera looks. A character no player
// controls is left alone.
//   Systems.Add<gameplay::PlayerCharacterInputWorld>(
//       {.Name = "my_game.player_character_input", .Stage = world::SystemStage::Input},
//       gameplay::ApplyPlayerCharacterInput, OutError);
// A game with other controls (riding, menus, AI) writes the CharacterMoveInputComponent from its own system instead.
void ApplyPlayerCharacterInput(PlayerCharacterInputWorld& World);

}  // namespace plana::gameplay
