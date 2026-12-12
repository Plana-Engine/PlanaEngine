#include "plana/anim/AnimationTuning.h"

namespace plana::anim {

const core::TypeDescriptor& AnimationTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = [] {
        using Self = AnimationTuningParams;
        core::TypeBuilder<Self> Builder("AnimationTuningParams", "Animation LOD distances every character shares");
        Builder
            .Field(
                "EnableLodThrottling",
                &Self::EnableLodThrottling,
                core::FieldFlags::Default,
                "Throttle distant non-player character skeletal evaluation rates"
            )
            .Field(
                "LodHalfRateDistanceM",
                &Self::LodHalfRateDistanceM,
                core::FieldFlags::Default,
                "Viewer distance in meters where crowd animation steps at 1/2 rate"
            )
            .AtLeast(1.0)
            .Field(
                "LodQuarterRateDistanceM",
                &Self::LodQuarterRateDistanceM,
                core::FieldFlags::Default,
                "Viewer distance in meters where crowd animation steps at 1/4 rate"
            );
        return Builder.Build();
    }();
    return Descriptor;
}

}  // namespace plana::anim
