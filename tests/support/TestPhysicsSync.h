#pragma once

// The bodies of physics.sync_from_world, physics.step and physics.sync_to_world for tests that step a PhysicsWorld by
// hand, outside a Runtime: the views they take need the physics WriteKey, which tests (like the physics module) can
// name.

#include "PhysicsWriteKey.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::test {

inline void SyncPhysicsFromWorld(physics::PhysicsWorld& Physics, world::World& Target, f64 FixedDeltaSec) {
    Physics.SyncFromWorld(physics::PhysicsSourceWorld(Target, physics::PhysicsWrite), static_cast<f32>(FixedDeltaSec));
}

inline void StepPhysics(physics::PhysicsWorld& Physics, world::World& Target, f64 FixedDeltaSec) {
    Physics.Step(physics::PhysicsStepWorld(Target, physics::PhysicsWrite), static_cast<f32>(FixedDeltaSec));
}

inline void SyncPhysicsToWorld(physics::PhysicsWorld& Physics, world::World& Target) {
    Physics.SyncToWorld(physics::PhysicsResultWorld(Target, physics::PhysicsWrite));
}

}  // namespace plana::test
