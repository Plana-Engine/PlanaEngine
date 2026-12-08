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
            .Requires<physics::CharacterControllerComponent>()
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
    // Each player steers the character it controls with its own slot's input.
    World.Each<PlayerComponent>([&](world::EntityId /*PlayerEntity*/, const PlayerComponent& Player) {
        const world::EntityId Entity = World.Resolve(Player.Controlled);
        auto* const Character = World.TryGet<physics::CharacterControllerComponent>(Entity);
        const auto* const Control = World.TryGet<PlayerCharacterControlComponent>(Entity);
        if (Character == nullptr || Control == nullptr || !Character->Enabled) {
            return;
        }
        const platform::ResolvedInputActions& Input = World.GetPlayerInput(Player);
        for (const auto& [Target, Yaw] : LookYaws) {
            if (Target == Entity) {
                Character->ReferenceYawRad = Yaw;
                break;
            }
        }
        Character->MoveInput = Input.MoveVector;
        Character->Crouch = Input.IsActionDown("crouch");
        // The capsule in use is last tick's (physics switches it after this system).
        const auto* CharacterRun = World.TryGet<physics::CharacterControllerRuntimeComponent>(Entity);
        if (CharacterRun != nullptr && CharacterRun->UsingCrouchShape) {
            Character->MoveSpeedMps = Control->CrouchSpeedMps;
        } else if (Input.IsActionDown("sprint")) {
            Character->MoveSpeedMps = Control->SprintSpeedMps;
        } else {
            Character->MoveSpeedMps = Control->WalkSpeedMps;
        }
        if (Input.WasActionPressed("jump")) {
            World.SendRequest(physics::CharacterJumpRequest{.Target = World.MakeRef(Entity)});
        }
    });
}

}  // namespace plana::gameplay
