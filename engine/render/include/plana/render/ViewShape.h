#pragma once

#include <cmath>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

struct ViewShape {
    core::Vec2 HalfSlope{0.0f, 0.0f};
    core::Vec2 HalfOffset{0.0f, 0.0f};

    [[nodiscard]] core::Vec2 HalfExtentAt(f32 Depth) const noexcept {
        return (HalfSlope * Depth) + HalfOffset;
    }

    [[nodiscard]] f32 NearestDepthAtDistance(f32 Distance) const noexcept {
        return (Distance - glm::length(HalfOffset)) / std::sqrt(1.0f + glm::dot(HalfSlope, HalfSlope));
    }
};

}  // namespace plana::render
