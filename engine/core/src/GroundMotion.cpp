#include "plana/core/GroundMotion.h"

#include <numbers>

namespace plana::core {

Vec2 StepGroundVelocity(
    Vec2 Velocity,
    Vec2 Desired,
    Vec2 Facing,
    bool HasInput,
    const GroundMoveLimits& Limits,
    f32 DeltaSec
) {
    if (Limits.FaceBeforeAccelerating && HasInput && glm::length(Desired) > 1e-4f) {
        Desired *= std::clamp(glm::dot(Facing, glm::normalize(Desired)), 0.0f, 1.0f);
    }
    const f32 DesiredSpeedMps = glm::length(Desired);
    const f32 SpeedMps = glm::length(Velocity);
    const bool SlowingDown = !HasInput || (DesiredSpeedMps < SpeedMps && glm::dot(Desired, Velocity) > 0.0f);
    const f32 SpeedStepMps = (SlowingDown ? Limits.DecelerationMps2 : Limits.AccelerationMps2) * DeltaSec;

    if (Limits.TurnFrictionPerSec > 0.0f && Limits.TurnRateRadPerSec > 0.0f && DesiredSpeedMps > 1e-4f &&
        SpeedMps > 1e-4f) {
        // Swing the velocity toward the wanted direction at its current speed, so a turn keeps the pace, never faster
        // than the body turns (the character never walks sideways); the acceleration then changes only the speed.
        // The last half degree is left to the plain acceleration below.
        constexpr f32 MinSwingRad = 0.01f;
        const f32 TurnRad = std::atan2(Velocity.y * Desired.x - Velocity.x * Desired.y, glm::dot(Velocity, Desired));
        if (std::abs(TurnRad) < GroundMaxSwingRad && std::abs(TurnRad) > MinSwingRad) {
            const f32 MaxStepRad = Limits.TurnRateRadPerSec * DeltaSec;
            const f32 StepRad =
                std::clamp(TurnRad * std::min(1.0f, Limits.TurnFrictionPerSec * DeltaSec), -MaxStepRad, MaxStepRad);
            const f32 Cos = std::cos(StepRad);
            const f32 Sin = std::sin(StepRad);
            const Vec2 Swung{Velocity.x * Cos + Velocity.y * Sin, -Velocity.x * Sin + Velocity.y * Cos};
            const f32 NextSpeedMps = SpeedMps + std::clamp(DesiredSpeedMps - SpeedMps, -SpeedStepMps, SpeedStepMps);
            return Swung * (NextSpeedMps / SpeedMps);
        }
    }

    const Vec2 Delta = Desired - Velocity;
    const f32 DeltaLength = glm::length(Delta);
    if (DeltaLength <= SpeedStepMps || DeltaLength <= 1e-5f) {
        return Desired;
    }
    return Velocity + Delta / DeltaLength * SpeedStepMps;
}

f32 FacingTurnStepRad(f32 RemainingRad, f32 TurnRateRadPerSec, f32 DeltaSec) {
    const f32 MaxStepRad = TurnRateRadPerSec * DeltaSec;
    const f32 EaseFraction = std::min(1.0f, 3.0f * MaxStepRad / std::numbers::pi_v<f32>);
    return std::clamp(RemainingRad * EaseFraction, -MaxStepRad, MaxStepRad);
}

}  // namespace plana::core
