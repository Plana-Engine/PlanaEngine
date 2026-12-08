#include "plana/world/EngineTuningStore.h"

#include "plana/world/TuningStoreImpl.h"

namespace plana::world {

const core::TypeDescriptor& EngineTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = [] {
        core::TypeBuilder<EngineTuningParams> Builder(
            "EngineTuning",
            "Live-tunable simulation speed, free-fly camera and animation LOD parameters"
        );
        Builder
            .Field(
                "SimulationSpeedScale",
                &EngineTuningParams::SimulationSpeedScale,
                core::FieldFlags::Default,
                "Multiplier applied to fixed-timestep kinematic/simulation delta"
            )
            .Field(
                "CameraMoveSpeed",
                &EngineTuningParams::CameraMoveSpeed,
                core::FieldFlags::Default,
                "Free-camera translation speed in m/s"
            )
            .Field(
                "CameraSprintMultiplier",
                &EngineTuningParams::CameraSprintMultiplier,
                core::FieldFlags::Default,
                "Sprint speed multiplier when Sprint button is held"
            )
            .Field(
                "CameraLookSensitivity",
                &EngineTuningParams::CameraLookSensitivity,
                core::FieldFlags::Default,
                "Mouse/stick look sensitivity in radians/pixel"
            )
            .Field(
                "EnableAnimationLodThrottling",
                &EngineTuningParams::EnableAnimationLodThrottling,
                core::FieldFlags::Default,
                "Throttle distant non-player character skeletal evaluation rates"
            )
            .Field(
                "AnimationLodHalfRateDistanceM",
                &EngineTuningParams::AnimationLodHalfRateDistanceM,
                core::FieldFlags::Default,
                "Viewer distance in meters where crowd animation steps at 1/2 rate"
            )
            .AtLeast(1.0)
            .Field(
                "AnimationLodQuarterRateDistanceM",
                &EngineTuningParams::AnimationLodQuarterRateDistanceM,
                core::FieldFlags::Default,
                "Viewer distance in meters where crowd animation steps at 1/4 rate"
            );
        return Builder.Build();
    }();
    return Descriptor;
}

template class TuningStore<EngineTuningParams>;

}  // namespace plana::world
