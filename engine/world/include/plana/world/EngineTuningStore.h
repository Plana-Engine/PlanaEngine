#pragma once

#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/TuningStore.h"

namespace plana::world {

// Engine-wide simulation speed, free-fly camera and animation LOD values ("engine" tuning domain,
// `content/config/engine.json`). Render settings are the "render" domain (runtime::RenderTuningParams).
struct EngineTuningParams {
    f64 SimulationSpeedScale = 1.0;
    f32 CameraMoveSpeed = 8.0f;
    f32 CameraSprintMultiplier = 2.5f;
    f32 CameraLookSensitivity = 0.0025f;

    bool EnableAnimationLodThrottling = true;
    f32 AnimationLodHalfRateDistanceM = 28.0f;
    f32 AnimationLodQuarterRateDistanceM = 55.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
    [[nodiscard]] static std::string_view DomainKey() noexcept {
        return "engine";
    }
};

using EngineTuningStore = TuningStore<EngineTuningParams>;

}  // namespace plana::world
