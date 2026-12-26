#include "plana/core/GroundMotion.h"

#include <numbers>

namespace plana::core {

namespace {

constexpr f32 NoMotionMps = 1e-4f;
constexpr f32 SmallestSwingRad = 0.01f;

// The angle that turns From toward To the short way; positive turns the same way as +yaw.
[[nodiscard]] f32 TurnBetweenRad(Vec2 FromXz, Vec2 ToXz) {
    return std::atan2(FromXz.y * ToXz.x - FromXz.x * ToXz.y, glm::dot(FromXz, ToXz));
}

[[nodiscard]] Vec2 TurnedBy(Vec2 DirectionXz, f32 TurnRad) {
    const f32 Cos = std::cos(TurnRad);
    const f32 Sin = std::sin(TurnRad);
    return Vec2{DirectionXz.x * Cos + DirectionXz.y * Sin, -DirectionXz.x * Sin + DirectionXz.y * Cos};
}

[[nodiscard]] Vec2 MovedToward(Vec2 Current, Vec2 Target, f32 MaxStep) {
    const Vec2 Remaining = Target - Current;
    const f32 Distance = glm::length(Remaining);
    if (Distance <= MaxStep || Distance <= 1e-5f) {
        return Target;
    }
    return Current + Remaining / Distance * MaxStep;
}

}  // namespace

Vec2 StepGroundVelocity(
    Vec2 VelocityXz,
    Vec2 DesiredXz,
    Vec2 FacingXz,
    bool HasInput,
    const GroundMoveLimits& Limits,
    f32 DeltaSec
) {
    const f32 AccelerationMps2 =
        Limits.FullSpeedSec > 0.0f ? glm::length(DesiredXz) / Limits.FullSpeedSec : Limits.AccelerationMps2;
    if (Limits.FaceBeforeAccelerating && HasInput && glm::length(DesiredXz) > NoMotionMps) {
        DesiredXz *= std::clamp(glm::dot(FacingXz, glm::normalize(DesiredXz)), 0.0f, 1.0f);
    }
    const f32 DesiredSpeedMps = glm::length(DesiredXz);
    const f32 SpeedMps = glm::length(VelocityXz);
    const bool SlowingDown = !HasInput || (DesiredSpeedMps < SpeedMps && glm::dot(DesiredXz, VelocityXz) > 0.0f);
    const f32 SpeedStepMps = (SlowingDown ? Limits.DecelerationMps2 : AccelerationMps2) * DeltaSec;

    const bool CanSwing = Limits.TurnFrictionPerSec > 0.0f && Limits.TurnRateRadPerSec > 0.0f &&
        DesiredSpeedMps > NoMotionMps && SpeedMps > NoMotionMps;
    const f32 TurnRad = CanSwing ? TurnBetweenRad(VelocityXz, DesiredXz) : 0.0f;
    if (std::abs(TurnRad) > SmallestSwingRad && std::abs(TurnRad) < GroundReverseTurnRad) {
        const f32 MaxTurnStepRad = Limits.TurnRateRadPerSec * DeltaSec;
        const f32 TurnStepRad =
            std::clamp(TurnRad * std::min(1.0f, Limits.TurnFrictionPerSec * DeltaSec), -MaxTurnStepRad, MaxTurnStepRad);
        const f32 NextSpeedMps = SpeedMps + std::clamp(DesiredSpeedMps - SpeedMps, -SpeedStepMps, SpeedStepMps);
        return TurnedBy(VelocityXz, TurnStepRad) * (NextSpeedMps / SpeedMps);
    }
    return MovedToward(VelocityXz, DesiredXz, SpeedStepMps);
}

f32 FacingTurnStepRad(f32 RemainingRad, f32 TurnRateRadPerSec, f32 DeltaSec) {
    const f32 MaxStepRad = TurnRateRadPerSec * DeltaSec;
    // Turns at full rate until 60 degrees remain, then slows down with the angle that remains.
    const f32 EaseFraction = std::min(1.0f, 3.0f * MaxStepRad / std::numbers::pi_v<f32>);
    return std::clamp(RemainingRad * EaseFraction, -MaxStepRad, MaxStepRad);
}

}  // namespace plana::core
