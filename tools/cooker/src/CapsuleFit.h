#pragma once

#include <array>
#include <functional>
#include <span>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::cooker {

struct SurfacePoint {
    core::Vec3 PositionM{0.0f, 0.0f, 0.0f};
    f32 AreaM2 = 0.0f;
};

struct FittedCapsule {
    core::Vec3 StartM{0.0f, 0.0f, 0.0f};
    core::Vec3 EndM{0.0f, 0.0f, 0.0f};
    f32 StartRadiusM = 0.0f;
    f32 EndRadiusM = 0.0f;
};

// The numbers in meters that a capsule is made of. Unused ones stay zero.
using CapsuleNumbers = std::array<f32, 6>;

// Finds the capsule with the least distance to a surface, as in "Keep it SMPL" (Bogo et al. 2016), section 3.1, by the
// Levenberg-Marquardt method. Cauchy weights keep ornaments that stand off the body from pulling at it.
[[nodiscard]] FittedCapsule FitCapsule(
    std::span<const SurfacePoint> Surface,
    CapsuleNumbers Start,
    usize NumberCount,
    const std::function<FittedCapsule(const CapsuleNumbers&)>& MakeCapsule
);

}  // namespace plana::cooker
