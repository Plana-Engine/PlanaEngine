#pragma once

#include <string>

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {

// The world module's systems (AGENTS.md rule `scheduled-systems`). The runtime calls it once; each system names only
// its stage, and the runtime's stage table orders it.
//   world.sync_tick_start_transforms (Input): the GlobalTransforms the tick starts from, edits made between ticks
//   included, before anything moves.
//   world.apply_commands (PrePhysics): a sync point (SystemScheduler::AddSyncPoint) between the game's PrePhysics
//   systems and physics, so prefabs a game spawned this tick get their bodies and move this tick.
//   world.sync_transforms (TransformSync): every entity's GlobalTransform and GlobalVisibility from its own and its
//   parents' (World::SyncTransforms).
//   world.sync_camera_transforms (PostPhysics, after gameplay.camera_rig): the same again once the camera rigs placed
//   their cameras, for the PostPhysics and Animation systems that read where the camera is.
//   world.sync_frame_transforms (FrameUpdate): the same once per rendered frame, after what moves between ticks (the
//   free-fly camera), so the frame is extracted from current world poses.
//   world.select_active_camera (FrameUpdate): the ActiveCamera resource for the frame (UpdateActiveCamera).
//   world.sync_animated_transforms (Animation, after anim.finish): the same again once the bone sockets are placed, so
//   a child on a bone socket follows this tick's pose.
[[nodiscard]] core::Result<void> AddWorldSystems(SystemScheduler& Systems);

}  // namespace plana::world
