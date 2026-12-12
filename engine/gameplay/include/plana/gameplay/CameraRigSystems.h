#pragma once

#include <string>

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::gameplay {

class CameraRigEngine;

// The camera rig system and service (AGENTS.md rule `scheduled-systems`). The runtime calls it once; the runtime's
// stage table orders it.
//   gameplay.camera_rig (PostPhysics): spring arms and first-person cameras follow their targets this tick
//   (CameraRigEngine::Step); world.sync_camera_transforms after it gives the cameras their world poses.
//   gameplay.drawn_camera (Extract, first): where this frame draws the active camera (world::DrawnCamera): a rig turned
//   by the look input no tick has taken yet (DrawnCameraInput), a free-fly camera where it is, any other camera
//   blended between ticks (plana/world/DrawPose.h).
// Puts Rigs in TargetWorld as an engine service; Rigs must outlive TargetWorld's use of it.
[[nodiscard]] core::Result<void> AddCameraRigSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    CameraRigEngine& Rigs
);

}  // namespace plana::gameplay
