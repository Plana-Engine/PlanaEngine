#pragma once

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

    core::Degrees StartYawDeg{0.0f};
    core::Degrees StartPitchDeg{-16.0f};

    f32 ArmLengthM = 3.60f;
    core::Vec3 PivotOffsetM{0.0f, 1.52f, 0.0f};
    core::Vec3 ShoulderOffsetM{0.36f, 0.06f, 0.0f};
    f32 ProbeSphereRadiusM = 0.22f;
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
    // How far out to the shoulder the camera is: a wall beside the character leaves less room.
    f32 ShoulderFraction = 1.0f;
    bool WallOccluded = false;
    bool HasStarted = false;
    world::EntityRef Followed{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FirstPersonCameraComponent {
    bool Enabled = true;
    u32 FollowPlayerSlot = 0;
    world::EntityRef Target{};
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

template <typename SourceType, typename RigType>
[[nodiscard]] world::EntityId FindFollowedEntity(const SourceType& SourceWorld, const RigType& Rig) {
    if (Rig.Target.IsSet()) {
        return SourceWorld.Resolve(Rig.Target);
    }
    const world::EntityId PlayerEntity =
        SourceWorld.template Find<PlayerComponent>([&](world::EntityId, const PlayerComponent& Player) {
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

struct DrawnCameraInput {
    static constexpr std::string_view ResourceName = "DrawnCameraInput";
    using WriteKey = runtime::RuntimeWriteKey;

    core::Vec2 PendingLook{0.0f, 0.0f};
    bool FreeFlyMovesPerFrame = false;
};

void RegisterCameraRigComponents(world::World& TargetWorld);

[[nodiscard]] bool WantsMouseLock(const world::World& SourceWorld);

[[nodiscard]] core::Json InspectCameraRigs(const world::World& SourceWorld);

}  // namespace plana::gameplay
