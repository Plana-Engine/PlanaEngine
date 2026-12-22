#pragma once

#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::anim {

struct AnimationTuningParams {
    static constexpr std::string_view TuningName = "animation";

    bool EnableLodThrottling = true;
    f32 LodHalfRateDistanceM = 28.0f;
    f32 LodQuarterRateDistanceM = 55.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::anim
