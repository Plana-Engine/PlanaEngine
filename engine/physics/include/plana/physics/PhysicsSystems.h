#pragma once

#include <string>

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::physics {

class PhysicsWorld;

[[nodiscard]] core::Result<void> AddPhysicsSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PhysicsWorld& Physics
);

}  // namespace plana::physics
