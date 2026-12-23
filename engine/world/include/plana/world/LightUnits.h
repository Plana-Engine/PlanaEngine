#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

#include "plana/core/Types.h"

namespace plana::world::light_units {

[[nodiscard]] inline f32 ExposureFromEv100(f32 Ev100) noexcept {
    return 1.0f / (1.2f * std::exp2(Ev100));
}

[[nodiscard]] inline f32 CandelaFromLumens(f32 Lumens) noexcept {
    return Lumens / (4.0f * std::numbers::pi_v<f32>);
}

// Luminance of a surface that sends its light evenly, like paper, from its whole area.
[[nodiscard]] inline f32 NitsFromLumens(f32 Lumens, f32 AreaM2) noexcept {
    return Lumens / (std::numbers::pi_v<f32> * AreaM2);
}

[[nodiscard]] inline f32 SpotLumensFromFixtureLumens(f32 FixtureLumens, f32 OuterHalfAngleDeg) noexcept {
    const f32 HalfAngle = std::clamp(OuterHalfAngleDeg, 0.5f, 89.0f) * (std::numbers::pi_v<f32> / 180.0f);
    return 2.0f * FixtureLumens / (1.0f - std::cos(HalfAngle));
}

}  // namespace plana::world::light_units
