#include "plana/gameplay/PlayerCharacterInput.h"

#include <utility>
#include <vector>

#include "plana/physics/PhysicsRequests.h"
#include "plana/platform/InputActionMap.h"
#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& PlayerCharacterControlComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PlayerCharacterControlComponent>(
            "PlayerCharacterControl",
            "The local player steers this character on foot (walk, sprint, crouch, jump) at these speeds."
        )
            .Requires<physics::CharacterMoveInputComponent>()
            .MarkRootOnly()
            .Field("WalkSpeedMps", &PlayerCharacterControlComponent::WalkSpeedMps)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("SprintSpeedMps", &PlayerCharacterControlComponent::SprintSpeedMps)
            .AtLeast(0.0)
            .Step(0.05)
            .Field("CrouchSpeedMps", &PlayerCharacterControlComponent::CrouchSpeedMps)
            .AtLeast(0.0)
            .Step(0.05)
            .Build();
    return Descriptor;
}

void RegisterPlayerCharacterControlComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<PlayerCharacterControlComponent>();
}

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
        const auto* const Control = World.TryGet<PlayerCharacterControlComponent>(Entity);
        if (Character == nullptr || MoveIntent == nullptr || Control == nullptr || !Character->Enabled) {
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
            MoveIntent->MoveSpeedMps = Control->CrouchSpeedMps;
        } else if (Input.IsActionDown("sprint"_id)) {
            MoveIntent->MoveSpeedMps = Control->SprintSpeedMps;
        } else {
            MoveIntent->MoveSpeedMps = Control->WalkSpeedMps;
        }
        if (Input.WasActionPressed("jump"_id)) {
            World.SendRequest(physics::CharacterJumpRequest{.Target = World.MakeRef(Entity)});
        }
    });
}

}  // namespace plana::gameplay
