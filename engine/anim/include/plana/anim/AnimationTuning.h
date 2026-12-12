#pragma once

#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::anim {

// Animation values the whole game shares (tuning resource "animation", `content/config/animation.json`): how far from
// the viewer crowd characters step their skeletons at a lower rate. anim.prepare reads it.
struct AnimationTuningParams {
    static constexpr std::string_view TuningName = "animation";

    // Throttle distant non-player character skeletal evaluation rates.
    bool EnableLodThrottling = true;
    // Viewer distance where crowd animation steps at 1/2 rate.
    f32 LodHalfRateDistanceM = 28.0f;
    // Viewer distance where crowd animation steps at 1/4 rate (at least 1 m past the half-rate distance).
    f32 LodQuarterRateDistanceM = 55.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::anim
