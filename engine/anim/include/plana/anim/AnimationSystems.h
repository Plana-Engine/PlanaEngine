#pragma once

#include <string>

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}

namespace plana::anim {

class AnimationEngine;

[[nodiscard]] core::Result<void> AddAnimationSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    AnimationEngine& Animation
);

}
