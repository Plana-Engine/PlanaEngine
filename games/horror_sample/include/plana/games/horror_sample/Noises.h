#pragma once

// Noises the chaser hears (ai::NoiseRequest): a character with RunningNoiseComponent is heard while it runs. Doors are
// heard when used (Doors.h).

#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

struct RunningNoiseComponent {
    f32 MinSpeedMps = 3.0f;
    f32 RangeM = 12.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

[[nodiscard]] bool IsHeardRunning(const RunningNoiseComponent& Noise, f32 SpeedMps);

void RegisterNoiseComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterNoiseSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
