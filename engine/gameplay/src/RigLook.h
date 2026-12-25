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

[[nodiscard]] inline core::Vec3 ShoulderOffsetM(const ThirdPersonCameraComponent& Rig, const RigLook& Look) noexcept {
    return (Look.HorizontalRight() * Rig.ShoulderOffsetM.x) + (core::Axis::Up * Rig.ShoulderOffsetM.y);
}

// How much of MoveM the camera can go from From before a wall stops it: 1 = all of it.
[[nodiscard]] inline f32 FreeFraction(
    const physics::PhysicsWorld& Physics,
    const ThirdPersonCameraComponent& Rig,
    const core::WorldPosition64& From,
    const core::Vec3& MoveM,
    std::array<world::EntityId, 2> Ignored
) {
    const f32 DistanceM = glm::length(MoveM);
    if (!Physics.IsInitialized() || DistanceM <= 0.0f) {
        return 1.0f;
    }
    const physics::SweepHit Wall = Physics.SweepSphereClosest({
        .Start = From,
        .End = From.Translated(MoveM),
        .Radius = Rig.ProbeSphereRadiusM,
        .Filter = {
            .LayerMask = Physics.LayerBit(physics::DefaultPhysicsLayer),
            .MotionMask = physics::StaticAndKinematicMotionMask,
            .IgnoreEntities = Ignored
        },
    });
    if (!Wall.Hit) {
        return 1.0f;
    }
    constexpr f32 WallMarginM = 0.04f;
    return std::max(0.0f, static_cast<f32>(Wall.Fraction) - (WallMarginM / DistanceM));
}

[[nodiscard]] inline f32 FreeArmLengthM(
    const physics::PhysicsWorld& Physics,
    const ThirdPersonCameraComponent& Rig,
    const core::WorldPosition64& Pivot,
    const RigLook& Look,
    std::array<world::EntityId, 2> Ignored
) {
    return Rig.ArmLengthM * FreeFraction(Physics, Rig, Pivot, -Look.Forward() * Rig.ArmLengthM, Ignored);
}

// How far out to the shoulder the camera can be before a wall beside the character stops it. The shoulder also gives
// way by the share of the arm it would cost, so that a slight turn beside a wall does not pull the camera in.
[[nodiscard]] inline f32 FreeShoulderFraction(
    const physics::PhysicsWorld& Physics,
    const ThirdPersonCameraComponent& Rig,
    const core::WorldPosition64& Center,
    const RigLook& Look,
    std::array<world::EntityId, 2> Ignored
) {
    const core::Vec3 Shoulder = ShoulderOffsetM(Rig, Look);
    const f32 Free = FreeFraction(Physics, Rig, Center, Shoulder, Ignored);
    const f32 CenterArmM = FreeArmLengthM(Physics, Rig, Center, Look, Ignored);
    const f32 ShoulderArmM = FreeArmLengthM(Physics, Rig, Center.Translated(Shoulder * Free), Look, Ignored);
    return Free * (1.0f - (std::max(0.0f, CenterArmM - ShoulderArmM) / Rig.ArmLengthM));
}

}  // namespace plana::gameplay
