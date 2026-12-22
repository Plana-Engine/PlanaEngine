#pragma once

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::runtime {

[[nodiscard]] core::Result<void> AddInterpolationSystems(world::SystemScheduler& Systems);

}  // namespace plana::runtime
