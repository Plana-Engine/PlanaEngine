#pragma once

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::core {

struct GroundMoveLimits {
    f32 AccelerationMps2 = 0.0f;
    // Above 0, the mover reaches any asked speed in this time and AccelerationMps2 is not used.
    f32 FullSpeedSec = 0.0f;
    f32 DecelerationMps2 = 0.0f;
    f32 TurnRateRadPerSec = 0.0f;
    f32 TurnFrictionPerSec = 0.0f;
    bool FaceBeforeAccelerating = false;
};

// Asked to turn by less than this, a moving character swings its velocity around. Above it, it brakes and reverses.
inline constexpr f32 GroundReverseTurnRad = 1.75f;

[[nodiscard]] Vec2 StepGroundVelocity(
    Vec2 VelocityXz,
    Vec2 DesiredXz,
    Vec2 FacingXz,
    bool HasInput,
    const GroundMoveLimits& Limits,
    f32 DeltaSec
);

[[nodiscard]] f32 FacingTurnStepRad(f32 RemainingRad, f32 TurnRateRadPerSec, f32 DeltaSec);

}  // namespace plana::core
