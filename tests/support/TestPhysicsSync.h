#pragma once

// physics.sync_to_world's body for tests that step a PhysicsWorld by hand, outside a Runtime: the view it takes needs
// the physics WriteKey, which tests (like the physics module) can name.

#include "PhysicsWriteKey.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::test {

inline void SyncPhysicsToWorld(physics::PhysicsWorld& Physics, world::World& Target) {
    Physics.SyncToWorld(physics::PhysicsResultWorld(Target, physics::PhysicsWrite));
}

}  // namespace plana::test
