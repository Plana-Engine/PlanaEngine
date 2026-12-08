#include "plana/gameplay/PlayerCharacterInput.h"

#include <utility>
#include <vector>

#include "plana/physics/PhysicsRequests.h"
#include "plana/platform/InputActionMap.h"

namespace plana::gameplay {

void ApplyPlayerCharacterInput(PlayerCharacterInputWorld& World) {
    const platform::ResolvedInputActions& Input = World.Input();
    // Character -> look yaw of the rig that follows it (the rigs' state from the last tick's runtime.camera_rig).
    std::vector<std::pair<world::EntityId, core::Radians>> LookYaws;
    World.Each<ThirdPersonCameraComponent>([&](world::EntityId Camera, const ThirdPersonCameraComponent& Rig) {
        const auto* RigRun = World.TryGet<ThirdPersonCameraRuntimeComponent>(Camera);
        if (Rig.Enabled && RigRun != nullptr) {
            LookYaws.emplace_back(World.Resolve(Rig.Target), core::ToRadians(RigRun->OrbitYawDeg));
        }
    });
    World.Each<FirstPersonCameraComponent>([&](world::EntityId Camera, const FirstPersonCameraComponent& Rig) {
        const auto* Look = World.TryGet<FirstPersonCameraRuntimeComponent>(Camera);
        if (Rig.Enabled && Look != nullptr) {
            LookYaws.emplace_back(World.Resolve(Rig.Target), core::ToRadians(Look->YawDeg));
        }
    });
    World.Each<physics::CharacterControllerComponent>([&](world::EntityId Entity,
                                                          physics::CharacterControllerComponent& Character) {
        if (!Character.Enabled || !Character.PlayerControlled) {
            return;
        }
        for (const auto& [Target, Yaw] : LookYaws) {
            if (Target == Entity) {
                Character.ReferenceYawRad = Yaw;
                break;
            }
        }
        Character.MoveInput = Input.MoveVector;
        Character.SprintHeld = Input.IsActionDown("sprint");
        Character.CrouchHeld = Input.IsActionDown("crouch");
        Character.JumpHeld = Input.IsActionDown("jump");
        if (Input.WasActionPressed("jump")) {
            World.SendRequest(physics::CharacterJumpRequest{.Target = World.MakeRef(Entity)});
        }
    });
}

}  // namespace plana::gameplay
