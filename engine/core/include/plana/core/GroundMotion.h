#pragma once

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::core {

// How a character on the ground changes its planar velocity and facing each tick. The character controller moves by
// these rules and motion matching steps the same rules forward to predict the path, so the two always agree.
struct GroundMoveLimits {
    f32 AccelerationMps2 = 0.0f;
    // Used to stop, and to ease off to a slower pace along the same way.
    f32 DecelerationMps2 = 0.0f;
    // Fastest facing turn, and fastest swing of the velocity.
    f32 TurnRateRadPerSec = 0.0f;
    // How quickly the velocity swings toward a new direction at its current speed (0 = no swing: the acceleration
    // alone bends the velocity, slowing the character through the turn).
    f32 TurnFrictionPerSec = 0.0f;
    // Speed up only as far as the body faces the input: asked to go behind, the character turns before it walks off
    // (a pivot start, as captured people do) instead of backing away while it turns.
    bool FaceBeforeAccelerating = false;
};

// Turns larger than this are not swung around but braked by the acceleration (a reversal).
inline constexpr f32 GroundMaxSwingRad = 1.75f;

// One tick of planar velocity: Velocity, Desired and Facing (unit) are [x, z] in any frame that turns about +Y.
// HasInput is false when the character is asked to stand still (Desired is then zero).
[[nodiscard]] Vec2 StepGroundVelocity(
    Vec2 Velocity,
    Vec2 Desired,
    Vec2 Facing,
    bool HasInput,
    const GroundMoveLimits& Limits,
    f32 DeltaSec
);

// One tick of facing turn (radians about +Y) toward a target RemainingRad away: eases out near the target and never
// turns faster than TurnRateRadPerSec, so a sharp reversal does not whip the body around within a few ticks. Take
// RemainingRad as atan2(x, z) of the target direction in the character's own frame, as the animation does, so a turn
// of exactly 180 degrees goes the same way round in both.
[[nodiscard]] f32 FacingTurnStepRad(f32 RemainingRad, f32 TurnRateRadPerSec, f32 DeltaSec);

}  // namespace plana::core
