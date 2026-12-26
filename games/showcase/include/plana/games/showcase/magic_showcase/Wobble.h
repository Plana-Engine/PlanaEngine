#pragma once

#include <cmath>
#include <numbers>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::games::showcase {

// A repeatable, uneven swing between about -1 and 1 on each axis: wind, a hand-held camera, a jolt.
[[nodiscard]] inline core::Vec3 Wobble(f32 TimeSec, f32 SpeedHz) {
    const f32 Phase = TimeSec * SpeedHz * 2.0f * std::numbers::pi_v<f32>;
    return core::Vec3{
               std::sin(Phase) + (0.5f * std::sin((Phase * 2.3f) + 1.0f)),
               std::sin((Phase * 1.13f) + 2.0f) + (0.5f * std::sin((Phase * 2.7f) + 0.4f)),
               std::sin((Phase * 0.91f) + 4.0f) + (0.5f * std::sin((Phase * 2.1f) + 3.0f)),
           } /
        1.5f;
}

}  // namespace plana::games::showcase
