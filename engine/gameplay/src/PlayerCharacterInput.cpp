#include "plana/gameplay/PlayerCharacterInput.h"

#include <utility>
#include <vector>

#include "plana/physics/PhysicsRequests.h"
#include "plana/platform/InputActionMap.h"
#include "plana/world/World.h"

namespace plana::gameplay {

void ApplyPlayerCharacterInput(PlayerCharacterInputWorld& World) {
    // Character -> look yaw of the rig that follows it (the rigs' state from the last tick's gameplay.camera_rig).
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
    // Each player steers the character it controls with its own slot's input.
    World.Each<PlayerComponent>([&](world::EntityId /*PlayerEntity*/, const PlayerComponent& Player) {
        const world::EntityId Entity = World.Resolve(Player.Controlled);
        const auto* const Character = World.TryGet<physics::CharacterControllerComponent>(Entity);
        auto* const MoveIntent = World.TryGet<physics::CharacterMoveInputComponent>(Entity);
        if (Character == nullptr || MoveIntent == nullptr || !Character->Enabled) {
            return;
        }
        const platform::ResolvedInputActions& Input = World.GetResource<PlayerInputs>().ForPlayer(Player);
        for (const auto& [Target, Yaw] : LookYaws) {
            if (Target == Entity) {
                MoveIntent->ReferenceYawRad = Yaw;
                break;
            }
        }
        MoveIntent->MoveInput = Input.MoveVector;
        MoveIntent->Crouch = Input.IsActionDown("crouch"_id);
        // The capsule in use is last tick's (physics switches it after this system).
        const auto* CharacterRun = World.TryGet<physics::CharacterControllerRuntimeComponent>(Entity);
        if (CharacterRun != nullptr && CharacterRun->UsingCrouchShape) {
            MoveIntent->MoveSpeedMps = Character->CrouchSpeedMps;
        } else if (Input.IsActionDown("sprint"_id)) {
            MoveIntent->MoveSpeedMps = Character->SprintSpeedMps;
        } else {
            MoveIntent->MoveSpeedMps = Character->WalkSpeedMps;
        }
        if (Input.WasActionPressed("jump"_id)) {
            World.SendRequest(physics::CharacterJumpRequest{.Target = World.MakeRef(Entity)});
        }
    });
}

}  // namespace plana::gameplay
