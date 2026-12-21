#include "plana/gameplay/PlayerCharacterInput.h"

#include <algorithm>
#include <vector>

#include "plana/physics/PhysicsRequests.h"
#include "plana/platform/InputActionMap.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

struct RigLookYaw {
    world::EntityId Camera{};
    world::EntityId Followed{};
    core::Radians Yaw{0.0f};
};

}  // namespace

void ApplyPlayerCharacterInput(PlayerCharacterInputWorld& World) {
    std::vector<RigLookYaw> LookYaws;
    World.Each<ThirdPersonCameraComponent>([&](world::EntityId Camera, const ThirdPersonCameraComponent& Rig) {
        const auto* RigRun = World.TryGet<ThirdPersonCameraRuntimeComponent>(Camera);
        if (Rig.Enabled && RigRun != nullptr) {
            LookYaws.push_back(
                {.Camera = Camera,
                 .Followed = FindFollowedEntity(World, Rig),
                 .Yaw = core::ToRadians(RigRun->OrbitYawDeg)}
            );
        }
    });
    World.Each<FirstPersonCameraComponent>([&](world::EntityId Camera, const FirstPersonCameraComponent& Rig) {
        const auto* Look = World.TryGet<FirstPersonCameraRuntimeComponent>(Camera);
        if (Rig.Enabled && Look != nullptr) {
            LookYaws.push_back(
                {.Camera = Camera, .Followed = FindFollowedEntity(World, Rig), .Yaw = core::ToRadians(Look->YawDeg)}
            );
        }
    });
    World.Each<FixedAngleCameraComponent>([&](world::EntityId Camera, const FixedAngleCameraComponent& Rig) {
        if (Rig.Enabled) {
            LookYaws.push_back(
                {.Camera = Camera, .Followed = FindFollowedEntity(World, Rig), .Yaw = core::ToRadians(Rig.YawDeg)}
            );
        }
    });
    // A character followed by several rigs (a first/third-person pair) moves relative to the one on screen.
    const world::EntityId ActiveCamera = world::ActiveCameraOf(World);
    std::ranges::stable_partition(LookYaws, [&](const auto& Entry) {
        return Entry.Camera == ActiveCamera;
    });
    World.Each<PlayerComponent>([&](world::EntityId /*PlayerEntity*/, const PlayerComponent& Player) {
        const world::EntityId Entity = World.Resolve(Player.Controlled);
        const auto* const Character = World.TryGet<physics::CharacterControllerComponent>(Entity);
        auto* const MoveIntent = World.TryGet<physics::CharacterMoveInputComponent>(Entity);
        if (Character == nullptr || MoveIntent == nullptr || !Character->Enabled) {
            return;
        }
        const platform::ResolvedInputActions& Input = World.GetResource<PlayerInputs>().ForPlayer(Player);
        for (const RigLookYaw& Rig : LookYaws) {
            if (Rig.Followed == Entity) {
                MoveIntent->ReferenceYawRad = Rig.Yaw;
                break;
            }
        }
        MoveIntent->MoveInput = Input.MoveVector;
        MoveIntent->Crouch = Input.IsActionDown("crouch"_id);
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
