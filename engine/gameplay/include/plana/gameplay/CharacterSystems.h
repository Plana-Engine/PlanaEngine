#pragma once

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::gameplay {

[[nodiscard]] core::Result<void> AddCharacterSystems(world::SystemScheduler& Systems);

}  // namespace plana::gameplay
