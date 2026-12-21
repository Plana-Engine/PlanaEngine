#pragma once

#include <cmath>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

// How wide a camera sees at each view depth: at depth z the visible region spans +-(HalfSlope * z + HalfOffset) to the
// right and up. A perspective camera has only a slope (tan of half its field of view), an orthographic one only an
// offset (half its view size), so code written against this works for both.
struct ViewShape {
    core::Vec2 HalfSlope{0.0f, 0.0f};
    core::Vec2 HalfOffset{0.0f, 0.0f};

    [[nodiscard]] core::Vec2 HalfExtentAt(f32 Depth) const noexcept {
        return (HalfSlope * Depth) + HalfOffset;
    }

    // The smallest view depth a visible point at Distance from the eye can have.
    [[nodiscard]] f32 NearestDepthAtDistance(f32 Distance) const noexcept {
        return (Distance - glm::length(HalfOffset)) / std::sqrt(1.0f + glm::dot(HalfSlope, HalfSlope));
    }
};

}  // namespace plana::render
