#pragma once

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::core {

struct GroundMoveLimits {
    f32 AccelerationMps2 = 0.0f;
    f32 DecelerationMps2 = 0.0f;
    f32 TurnRateRadPerSec = 0.0f;
    f32 TurnFrictionPerSec = 0.0f;
    bool FaceBeforeAccelerating = false;
};

inline constexpr f32 GroundMaxSwingRad = 1.75f;

[[nodiscard]] Vec2 StepGroundVelocity(
    Vec2 Velocity,
    Vec2 Desired,
    Vec2 Facing,
    bool HasInput,
    const GroundMoveLimits& Limits,
    f32 DeltaSec
);

[[nodiscard]] f32 FacingTurnStepRad(f32 RemainingRad, f32 TurnRateRadPerSec, f32 DeltaSec);

}  // namespace plana::core
