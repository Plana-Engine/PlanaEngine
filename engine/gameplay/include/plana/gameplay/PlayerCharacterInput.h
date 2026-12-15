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

void ApplyPlayerCharacterInput(PlayerCharacterInputWorld& World);

}  // namespace plana::gameplay
