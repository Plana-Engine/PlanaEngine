#pragma once

#include <algorithm>

#include "plana/core/Types.h"

namespace plana::games::showcase {

// 0 below 0, 1 above 1 and an eased curve between.
[[nodiscard]] inline f32 SmoothRamp(f32 Value) {
    const f32 Ratio = std::clamp(Value, 0.0f, 1.0f);
    return Ratio * Ratio * (3.0f - (2.0f * Ratio));
}

}  // namespace plana::games::showcase
