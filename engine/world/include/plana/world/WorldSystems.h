#pragma once

#include <string>

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {

[[nodiscard]] core::Result<void> AddWorldSystems(SystemScheduler& Systems);

}  // namespace plana::world
