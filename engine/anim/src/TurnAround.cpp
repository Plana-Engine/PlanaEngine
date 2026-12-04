#include "plana/anim/TurnAround.h"

#include <cmath>

namespace plana::anim {

f32 FootPoseDistanceM(const FootPoseFeature& A, const FootPoseFeature& B) noexcept {
    constexpr f32 VelocityHorizonSec = 0.1f;
    f32 Sum = 0.0f;
    for (usize Foot = 0; Foot < A.PositionsM.size(); ++Foot) {
        const core::Vec3 Position = A.PositionsM[Foot] - B.PositionsM[Foot];
        const core::Vec3 Velocity = (A.VelocitiesMps[Foot] - B.VelocitiesMps[Foot]) * VelocityHorizonSec;
        Sum += glm::dot(Position, Position) + glm::dot(Velocity, Velocity);
    }
    return std::sqrt(Sum);
}

f32 RemainingTurnRad(const core::Vec2& LocalDirection) noexcept {
    return std::atan2(LocalDirection.x, LocalDirection.y);
}

f32 ContinuousTurnRad(f32 YawRad, f32 StartYawRad, f32 TurnSign) noexcept {
    // Wrapped around a quarter turn along the way, so a turn past 180 degrees does not jump back.
    const f32 Center = TurnSign * glm::half_pi<f32>();
    return Center + std::remainder(YawRad - StartYawRad - Center, glm::two_pi<f32>());
}

}  // namespace plana::anim
