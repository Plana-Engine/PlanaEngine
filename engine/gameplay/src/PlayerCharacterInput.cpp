#include "plana/gameplay/PlayerCharacterInput.h"

#include <algorithm>
#include <vector>

#include "plana/physics/PhysicsRequests.h"
#include "plana/platform/InputActionMap.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/World.h"

namespace plana::gameplay {

namespace {

struct FollowingCamera {
    world::EntityId Camera{};
    world::EntityId Followed{};
    core::Radians LookYaw{0.0f};
};

// The active camera comes first, so it wins when several cameras follow one character.
[[nodiscard]] std::vector<FollowingCamera> ListFollowingCameras(const PlayerCharacterInputWorld& World) {
    std::vector<FollowingCamera> Cameras;
    const auto AddEnabled = [&](world::EntityId Camera, const auto& Rig, core::Degrees LookYawDeg) {
        if (Rig.Enabled) {
            Cameras.push_back(
                {.Camera = Camera, .Followed = FindFollowedEntity(World, Rig), .LookYaw = core::ToRadians(LookYawDeg)}
            );
        }
    };
    World.Each<ThirdPersonCameraComponent, ThirdPersonCameraRuntimeComponent>(
        [&](world::EntityId Camera,
            const ThirdPersonCameraComponent& Rig,
            const ThirdPersonCameraRuntimeComponent& Run) {
            AddEnabled(Camera, Rig, Run.OrbitYawDeg);
        }
    );
    World.Each<FirstPersonCameraComponent, FirstPersonCameraRuntimeComponent>(
        [&](world::EntityId Camera,
            const FirstPersonCameraComponent& Rig,
            const FirstPersonCameraRuntimeComponent& Run) {
            AddEnabled(Camera, Rig, Run.YawDeg);
        }
    );
    World.Each<FixedAngleCameraComponent>([&](world::EntityId Camera, const FixedAngleCameraComponent& Rig) {
        AddEnabled(Camera, Rig, Rig.YawDeg);
    });
    const world::EntityId Active = world::ActiveCameraOf(World);
    std::ranges::stable_partition(Cameras, [Active](const FollowingCamera& Entry) {
        return Entry.Camera == Active;
    });
    return Cameras;
}

}  // namespace

void ApplyPlayerCharacterInput(PlayerCharacterInputWorld& World) {
    const std::vector<FollowingCamera> Cameras = ListFollowingCameras(World);
    World.Each<PlayerComponent>([&](world::EntityId, const PlayerComponent& Player) {
        const world::EntityId Entity = World.Resolve(Player.Controlled);
        const auto* Character = World.TryGet<physics::CharacterControllerComponent>(Entity);
        auto* MoveIntent = World.TryGet<physics::CharacterMoveInputComponent>(Entity);
        if (Character == nullptr || MoveIntent == nullptr || !Character->Enabled || World.IsSteeredElsewhere(Entity)) {
            return;
        }
        if (const auto Camera = std::ranges::find(Cameras, Entity, &FollowingCamera::Followed);
            Camera != Cameras.end()) {
            MoveIntent->ReferenceYawRad = Camera->LookYaw;
        }
        const platform::ResolvedInputActions& Input = World.GetResource<PlayerInputs>().ForPlayer(Player);
        MoveIntent->MoveInput = Input.MoveVector;
        MoveIntent->Crouch = Input.HasAction("crouch"_id) && Input.IsActionDown("crouch"_id);
        const auto* CharacterRun = World.TryGet<physics::CharacterControllerRuntimeComponent>(Entity);
        if (CharacterRun != nullptr && CharacterRun->UsingCrouchShape) {
            MoveIntent->MoveSpeedMps = Character->CrouchSpeedMps;
        } else if (Input.HasAction("sprint"_id) && Input.IsActionDown("sprint"_id)) {
            MoveIntent->MoveSpeedMps = Character->SprintSpeedMps;
        } else {
            MoveIntent->MoveSpeedMps = Character->WalkSpeedMps;
        }
        if (Input.HasAction("jump"_id) && Input.WasActionPressed("jump"_id)) {
            World.SendRequest(physics::CharacterJumpRequest{.Target = World.MakeRef(Entity)});
        }
    });
}

}  // namespace plana::gameplay
