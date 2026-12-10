#pragma once

#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/CharacterComponents.h"

namespace plana::world {
class World;
}

namespace plana::gameplay {

// A character a player steers with the usual on-foot controls (ApplyPlayerCharacterInput) while a PlayerComponent
// controls it, and the ground speeds those controls ask for. A character without it is steered by other game code
// (AI, cutscenes, riding).
struct PlayerCharacterControlComponent {
    f32 WalkSpeedMps = 1.6f;
    f32 SprintSpeedMps = 4.0f;
    // While the character uses its crouching capsule (CharacterControllerRuntimeComponent.UsingCrouchShape).
    f32 CrouchSpeedMps = 1.6f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterPlayerCharacterControlComponents(world::World& TargetWorld);

using PlayerCharacterInputWorld = GameWorld<
    world::Reads<
        PlayerInputs,
        PlayerComponent,
        PlayerCharacterControlComponent,
        physics::CharacterControllerComponent,
        physics::CharacterControllerRuntimeComponent,
        ThirdPersonCameraComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraComponent,
        FirstPersonCameraRuntimeComponent>,
    world::Writes<physics::CharacterMoveInputComponent>,
    world::Sends<physics::CharacterJumpRequest>>;

// The usual on-foot player controls, for a game to register as its own Input-stage system (the engine never writes a
// character's inputs: AGENTS.md rule `write-owner`). Every enabled CharacterControllerComponent with a
// PlayerCharacterControlComponent that a PlayerComponent controls has its CharacterMoveInputComponent take that
// player's "move" axis this tick as MoveInput and the "crouch" action as Crouch, and MoveSpeedMps becomes the crouch
// speed while it uses the crouching capsule, else the sprint speed while "sprint" is held, else the walk speed. A
// "jump" press sends a physics::CharacterJumpRequest. ReferenceYawRad takes the look yaw of the enabled camera rig
// (ThirdPersonCamera or FirstPersonCamera) whose Target is the character, so "forward" is where the camera looks.
//   Systems.Add<gameplay::PlayerCharacterInputWorld>(
//       {.Name = "my_game.player_character_input", .Stage = world::SystemStage::Input},
//       gameplay::ApplyPlayerCharacterInput, OutError);
// A game with other controls (riding, menus, AI) writes the CharacterMoveInputComponent from its own system instead.
void ApplyPlayerCharacterInput(PlayerCharacterInputWorld& World);

}  // namespace plana::gameplay
