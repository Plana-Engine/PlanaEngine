#pragma once

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::weather {

void RegisterWeatherTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddWeatherSystems(world::SystemScheduler& Systems);

}  // namespace plana::weather
