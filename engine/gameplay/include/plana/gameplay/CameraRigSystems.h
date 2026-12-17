#pragma once

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::gameplay {

[[nodiscard]] core::Result<void> AddCameraRigSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
