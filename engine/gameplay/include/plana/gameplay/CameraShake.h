#pragma once

#include "plana/core/Angle.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

struct CameraShakeComponent {
    f32 MaxOffsetM = 0.08f;
    core::Degrees MaxAngleDeg{1.5f};
    f32 FrequencyHz = 9.0f;
    f32 FadeOutSec = 0.6f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GameplayWriteKey;

struct CameraShakeRuntimeComponent {
    using WriteKey = GameplayWriteKey;
    using RuntimeOf = CameraShakeComponent;

    f32 StrengthFraction = 0.0f;
    f64 ElapsedSec = 0.0;
    f32 PreviousStrengthFraction = 0.0f;
    f64 PreviousElapsedSec = 0.0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CameraShakeRequest {
    f32 StrengthFraction = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterCameraShakeTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddCameraShakeSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
