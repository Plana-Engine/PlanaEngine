#pragma once

#include <string>

namespace plana::world {
class SystemScheduler;
class World;
}  // namespace plana::world

namespace plana::anim {

class AnimationEngine;

// The anim module's systems and service (AGENTS.md rule `scheduled-systems`), one per AnimationStage (AnimationEngine.h
// says what each does), all in the Animation stage; the runtime's stage table orders them, and world.
// sync_animated_transforms after them gives bone socket children their world poses. They also use the AssetManager,
// JobSystem and EngineTuning services the runtime puts in the World. Puts Animation in TargetWorld as an engine
// service; Animation must outlive TargetWorld's use of it.
[[nodiscard]] bool AddAnimationSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    AnimationEngine& Animation,
    std::string& OutError
);

}  // namespace plana::anim
