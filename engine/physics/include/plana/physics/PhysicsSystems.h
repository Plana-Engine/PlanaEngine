#pragma once

#include <string>

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::physics {

class PhysicsWorld;

// The physics module's systems and service (AGENTS.md rule `scheduled-systems`). The runtime calls it once; each
// system names only its stage, and the runtime's stage table orders it.
//   physics.sync_from_world (PrePhysics): bodies, characters and ragdolls follow their components and requests
//   (PhysicsWorld::SyncFromWorld).
//   physics.step (Physics): Jolt advances one tick; contacts become CollisionMessages (PhysicsWorld::Step).
//   physics.sync_to_world (TransformSync): where the step left bodies, characters and ragdolls goes back into their
//   Transform and runtime components (PhysicsWorld::SyncToWorld).
//   physics.debug_draw (Extract): colliders, contacts, velocities and constraints as debug lines, as
//   world::DebugDrawParams turns them on (PhysicsWorld::EmitDebugDraw).
// Puts Physics in TargetWorld as an engine service; Physics must outlive TargetWorld's use of it.
[[nodiscard]] core::Result<void> AddPhysicsSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    PhysicsWorld& Physics
);

}  // namespace plana::physics
