#pragma once

#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/ActiveCamera.h"

namespace plana::gameplay {

using PlayerCharacterInputWorld = GameWorld<
    world::Reads<
        PlayerInputs,
        PlayerComponent,
        world::ActiveCamera,
        physics::CharacterControllerComponent,
        physics::CharacterControllerRuntimeComponent,
        ThirdPersonCameraComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraComponent,
        FirstPersonCameraRuntimeComponent,
        FixedAngleCameraComponent>,
    world::Writes<physics::CharacterMoveInputComponent>,
    world::Sends<physics::CharacterJumpRequest>>;

void ApplyPlayerCharacterInput(PlayerCharacterInputWorld& World);

}  // namespace plana::gameplay
