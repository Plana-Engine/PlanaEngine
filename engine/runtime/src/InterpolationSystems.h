#pragma once

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::runtime {

// The render interpolation system (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders it.
//   runtime.record_tick_start_poses (Input): copies every GlobalTransform and shown pose into the entity's
//       GlobalTransformRuntimeComponent before anything of the tick moves: the pose frames between this tick and the
//       next blend from
[[nodiscard]] core::Result<void> AddInterpolationSystems(world::SystemScheduler& Systems);

}  // namespace plana::runtime
