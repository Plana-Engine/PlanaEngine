#pragma once

#include <string>

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

class CameraRigEngine;

[[nodiscard]] core::Result<void> AddCameraRigSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    CameraRigEngine& Rigs
);

}  // namespace plana::gameplay
