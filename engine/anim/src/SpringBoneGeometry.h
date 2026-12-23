#pragma once

#include <algorithm>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::anim {

inline constexpr f32 MinBoneLength = 1.0e-6f;

[[nodiscard]] inline core::Vec3 TransformPoint(const core::Mat4& Matrix, const core::Vec3& Point) noexcept {
    return core::Vec3{Matrix * core::Vec4{Point, 1.0f}};
}

[[nodiscard]] inline core::Vec3 ClosestPointOnSegment(
    const core::Vec3& Point,
    const core::Vec3& Start,
    const core::Vec3& End
) noexcept {
    const core::Vec3 Segment = End - Start;
    const f32 LengthSquared = glm::dot(Segment, Segment);
    if (LengthSquared <= 1.0e-12f) {
        return Start;
    }
    return Start + Segment * std::clamp(glm::dot(Point - Start, Segment) / LengthSquared, 0.0f, 1.0f);
}

// How far along P0-P1 (0 to 1) the point nearest to the segment Q0-Q1 lies.
[[nodiscard]] inline f32 ClosestParamToSegment(
    const core::Vec3& P0,
    const core::Vec3& P1,
    const core::Vec3& Q0,
    const core::Vec3& Q1
) noexcept {
    const core::Vec3 D1 = P1 - P0;
    const core::Vec3 D2 = Q1 - Q0;
    const core::Vec3 R = P0 - Q0;
    const f32 A = glm::dot(D1, D1);
    const f32 E = glm::dot(D2, D2);
    if (A <= 1.0e-12f) {
        return 0.0f;
    }
    const f32 C = glm::dot(D1, R);
    if (E <= 1.0e-12f) {
        return std::clamp(-C / A, 0.0f, 1.0f);
    }
    const f32 B = glm::dot(D1, D2);
    const f32 F = glm::dot(D2, R);
    const f32 Denom = A * E - B * B;
    f32 S = Denom > 1.0e-12f ? std::clamp((B * F - C * E) / Denom, 0.0f, 1.0f) : 0.0f;
    const f32 T = (B * S + F) / E;
    if (T < 0.0f) {
        S = std::clamp(-C / A, 0.0f, 1.0f);
    } else if (T > 1.0f) {
        S = std::clamp((B - C) / A, 0.0f, 1.0f);
    }
    return S;
}

}  // namespace plana::anim
