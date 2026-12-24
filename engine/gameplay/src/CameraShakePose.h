#pragma once

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/gameplay/CameraShake.h"

namespace plana::gameplay {

// What a shake adds to the drawn camera, in the camera's own axes.
struct CameraShakePose {
    core::Vec3 OffsetM{0.0f, 0.0f, 0.0f};
    core::Quat Turn{1.0f, 0.0f, 0.0f, 0.0f};
};

// InterpolationAlpha goes from the previous tick (0) to the current one (1).
[[nodiscard]] CameraShakePose ResolveCameraShake(
    const CameraShakeComponent& Shake,
    const CameraShakeRuntimeComponent& Run,
    f64 InterpolationAlpha
);

}  // namespace plana::gameplay
