#pragma once

#include <optional>
#include <string_view>

#include "plana/core/Angle.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/gameplay/Player.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"

namespace plana::physics {
class PhysicsWorld;
}

namespace plana::runtime {
struct RuntimeWriteKey;
}

namespace plana::world {
class World;
}

namespace plana::gameplay {

struct ThirdPersonCameraComponent {
    bool Enabled = true;
    u32 FollowPlayerSlot = 0;
    world::EntityRef Target{};

    world::EntityRef PivotOverride{};

    bool LockMouse = false;

    core::Degrees StartYawDeg{0.0f};
    core::Degrees StartPitchDeg{-16.0f};

    f32 ArmLengthM = 3.60f;
    core::Vec3 PivotOffsetM{0.0f, 1.52f, 0.0f};
    core::Vec3 ShoulderOffsetM{0.36f, 0.06f, 0.0f};
    f32 ProbeSphereRadiusM = 0.22f;
    f32 MinWallClearanceDistanceM = 0.45f;
    f32 CollisionRecoverRatePerSec = 7.5f;
    core::Degrees PitchMinDeg{-70.0f};
    core::Degrees PitchMaxDeg{52.0f};
    f32 LookSensitivityDegPerUnit = 0.22f;
    core::Degrees FovDeg{58.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GameplayWriteKey;

struct ThirdPersonCameraRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = ThirdPersonCameraComponent;

    core::Degrees OrbitYawDeg{0.0f};
    core::Degrees OrbitPitchDeg{-16.0f};
    f32 CurrentArmLengthM = 3.60f;
    bool WallOccluded = false;
    bool HasStarted = false;
    world::EntityRef Followed{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FirstPersonCameraComponent {
    bool Enabled = true;
    u32 FollowPlayerSlot = 0;
    world::EntityRef Target{};
    bool LockMouse = true;
    core::Vec3 EyeOffsetM{0.0f, 1.6f, 0.0f};

    core::Degrees StartYawDeg{0.0f};
    core::Degrees StartPitchDeg{0.0f};
    core::Degrees PitchMinDeg{-85.0f};
    core::Degrees PitchMaxDeg{85.0f};
    f32 LookSensitivityDegPerUnit = 0.22f;
    core::Degrees FovDeg{75.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FirstPersonCameraRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = FirstPersonCameraComponent;

    core::Degrees YawDeg{0.0f};
    core::Degrees PitchDeg{0.0f};
    bool HasStarted = false;
    world::EntityRef Followed{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A camera that keeps one fixed angle and distance to the character it follows and never turns with the look input:
// top view (PitchDeg -90), side view (PitchDeg 0), quarter view (in between). With an orthographic Projection the
// distance only places the camera; OrthographicHeightM sets how much is seen.
struct FixedAngleCameraComponent {
    bool Enabled = true;
    u32 FollowPlayerSlot = 0;
    world::EntityRef Target{};
    core::Degrees YawDeg{0.0f};
    core::Degrees PitchDeg{-55.0f};
    f32 DistanceM = 14.0f;
    core::Vec3 PivotOffsetM{0.0f, 1.0f, 0.0f};
    core::Degrees FovDeg{40.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The entity a camera rig follows: its Target when one is set (a cutscene subject, a spectated character), else the
// character the player in slot FollowPlayerSlot controls now, so a respawned character needs no camera rewiring.
template <typename SourceType, typename RigType>
[[nodiscard]] world::EntityId FindFollowedEntity(const SourceType& SourceWorld, const RigType& Rig) {
    if (Rig.Target.IsSet()) {
        return SourceWorld.Resolve(Rig.Target);
    }
    const world::EntityId PlayerEntity =
        SourceWorld.template Find<PlayerComponent>([&](world::EntityId /*Entity*/, const PlayerComponent& Player) {
            return Player.Slot == Rig.FollowPlayerSlot;
        });
    const auto* const Player = SourceWorld.template TryGet<PlayerComponent>(PlayerEntity);
    return Player != nullptr ? SourceWorld.Resolve(Player->Controlled) : world::EntityId{};
}

struct CameraAimRequest {
    world::EntityRef Camera{};
    core::Degrees YawDeg{0.0f};
    core::Degrees PitchDeg{0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CameraRigView {
    core::WorldPosition64 Position{};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct DrawnCameraInput {
    static constexpr std::string_view ResourceName = "DrawnCameraInput";
    using WriteKey = runtime::RuntimeWriteKey;

    core::Vec2 PendingLook{0.0f, 0.0f};
    bool FreeFlyMovesPerFrame = false;
};

using CameraRigStepWorld = world::SystemWorld<
    world::Reads<
        world::CameraComponent,
        ThirdPersonCameraComponent,
        FirstPersonCameraComponent,
        FixedAngleCameraComponent,
        PlayerComponent,
        PlayerInputs,
        world::FixedTime,
        physics::PhysicsWorld>,
    world::Writes<
        world::TransformComponent,
        world::ProjectionComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraRuntimeComponent>,
    world::Sends<>,
    world::Takes<CameraAimRequest>>;

using CameraRigDrawWorld = world::SystemWorld<
    world::Reads<
        world::TransformComponent,
        world::ChildOfComponent,
        ThirdPersonCameraComponent,
        ThirdPersonCameraRuntimeComponent,
        FirstPersonCameraComponent,
        FirstPersonCameraRuntimeComponent,
        PlayerComponent>,
    world::Writes<>>;

// The 3rd-person spring arm (Jolt sphere-sweep wall avoidance, an optional pivot override entity), the
// first-person camera and the fixed-angle camera. Their values are fields of the rig components; these functions hold
// no state.
void RegisterCameraRigComponents(world::World& TargetWorld);

void StepCameraRigs(CameraRigStepWorld TargetWorld);

[[nodiscard]] std::optional<core::Quat> ResolveFirstPersonLook(
    CameraRigDrawWorld SourceWorld,
    world::EntityId CameraEntity,
    const core::Vec2& PendingLookDelta
);

[[nodiscard]] std::optional<CameraRigView> ResolveThirdPersonView(
    CameraRigDrawWorld SourceWorld,
    const physics::PhysicsWorld& Physics,
    world::EntityId CameraEntity,
    const core::Vec2& PendingLookDelta,
    const core::DVec3& PivotDrawOffset
);

[[nodiscard]] world::EntityId FindThirdPersonPivot(CameraRigDrawWorld SourceWorld, world::EntityId CameraEntity);

// The direction a fixed-angle rig looks along (negative pitch looks down, as in a Transform rotation).
[[nodiscard]] core::Quat FixedAngleRotation(core::Degrees YawDeg, core::Degrees PitchDeg) noexcept;

// Whether the active camera is an enabled rig with LockMouse that follows something.
[[nodiscard]] bool WantsMouseLock(const world::World& SourceWorld);

// engine_state "camera_rig": how many rigs follow something and whether the mouse should lock.
[[nodiscard]] core::Json InspectCameraRigs(const world::World& SourceWorld);

}  // namespace plana::gameplay
