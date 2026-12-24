#pragma once

#include <algorithm>
#include <array>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"

namespace plana::gameplay {

struct RigLook {
    core::Degrees YawDeg{0.0f};
    core::Degrees PitchDeg{0.0f};

    [[nodiscard]] core::Quat Rotation() const noexcept {
        return core::QuatFromPitchYawRollDeg(core::Vec3{PitchDeg.Value, YawDeg.Value, 0.0f});
    }
    [[nodiscard]] core::Vec3 Forward() const noexcept {
        return core::YawPitchForward(core::ToRadians(YawDeg).Value, core::ToRadians(PitchDeg).Value);
    }
    [[nodiscard]] core::Vec3 HorizontalRight() const noexcept {
        return core::YawRight(core::ToRadians(YawDeg).Value);
    }
};

template <typename RigComponent>
[[nodiscard]] RigLook TurnedBy(const RigLook& Look, const core::Vec2& LookDelta, const RigComponent& Rig) noexcept {
    if (glm::dot(LookDelta, LookDelta) <= 1e-6f) {
        return Look;
    }
    const core::Vec2 TurnDeg = LookDelta * Rig.LookSensitivityDegPerUnit;
    return RigLook{
        .YawDeg = core::WrapSigned(Look.YawDeg - core::Degrees{TurnDeg.x}),
        .PitchDeg = std::clamp(Look.PitchDeg - core::Degrees{TurnDeg.y}, Rig.PitchMinDeg, Rig.PitchMaxDeg),
    };
}

template <typename WorldView>
[[nodiscard]] world::EntityId FindOrbitPivot(const WorldView& World, const ThirdPersonCameraComponent& Rig) {
    const world::EntityId Override = World.Resolve(Rig.PivotOverride);
    return World.template TryGet<world::TransformComponent>(Override) != nullptr ? Override
                                                                                 : FindFollowedEntity(World, Rig);
}

struct SpringArm {
    f32 LengthM = 0.0f;
    bool HitsWall = false;
};

// The arm from the pivot back to the camera, shortened where a wall is in the way.
[[nodiscard]] inline SpringArm FitArmToWalls(
    const physics::PhysicsWorld& Physics,
    const ThirdPersonCameraComponent& Rig,
    const core::WorldPosition64& Pivot,
    const core::Vec3& LookForward,
    std::array<world::EntityId, 2> Ignored
) {
    if (!Physics.IsInitialized()) {
        return SpringArm{.LengthM = Rig.ArmLengthM};
    }
    const physics::SweepHit Wall = Physics.SweepSphereClosest({
        .Start = Pivot,
        .End = Pivot.Translated(-LookForward * Rig.ArmLengthM),
        .Radius = Rig.ProbeSphereRadiusM,
        .Filter = {
            .LayerMask = Physics.LayerBit(physics::DefaultPhysicsLayer),
            .MotionMask = physics::StaticAndKinematicMotionMask,
            .IgnoreEntities = Ignored
        },
    });
    if (!Wall.Hit) {
        return SpringArm{.LengthM = Rig.ArmLengthM};
    }
    constexpr f32 WallMarginM = 0.04f;
    const f32 FreeM = (static_cast<f32>(Wall.Fraction) * Rig.ArmLengthM) - WallMarginM;
    return SpringArm{.LengthM = std::max(Rig.MinWallClearanceDistanceM, FreeM), .HitsWall = true};
}

}  // namespace plana::gameplay
