#pragma once

#include <string>

namespace plana::world {

class SystemScheduler;

// The world module's systems (AGENTS.md rule `scheduled-systems`). The runtime calls it once; each system names only
// its stage, and the runtime's stage table orders it.
//   world.apply_commands (PrePhysics): a sync point (SystemScheduler::AddSyncPoint) between the game's PrePhysics
//   systems and physics, so prefabs a game spawned this tick get their bodies and move this tick.
//   world.sync_transforms (TransformSync): every entity's GlobalTransform and GlobalVisibility from its own and its
//   parents' (World::SyncTransforms).
[[nodiscard]] bool AddWorldSystems(SystemScheduler& Systems, std::string& OutError);

}  // namespace plana::world
