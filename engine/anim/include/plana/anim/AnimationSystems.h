#pragma once

#include <string>

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::anim {

class AnimationEngine;

// The anim module's systems and service (AGENTS.md rule `scheduled-systems`): anim.ragdoll_pose (PostPhysics, the
// skeletons of active ragdolls, AnimationEngine::ApplyRagdollWorldPoses), then one per AnimationStage
// (AnimationEngine.h says what each does), all in the Animation stage; the runtime's stage table orders them, and
// world. sync_animated_transforms after them gives bone socket children their world poses. They also use the
// AssetManager and JobSystem services the runtime puts in the World and the animation tuning (AnimationTuningParams).
// anim.skeleton_debug_draw (Extract) draws skeletons as debug lines when world::DebugDrawParams::HumanoidSkeleton is
// on. Puts Animation in TargetWorld as an engine service; Animation must outlive TargetWorld's use of it.
[[nodiscard]] core::Result<void> AddAnimationSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    AnimationEngine& Animation
);

}  // namespace plana::anim
