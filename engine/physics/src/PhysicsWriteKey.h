#pragma once

#include "plana/world/World.h"

namespace plana::physics {

// The key World asks for before it hands out a writable CharacterRuntimeComponent, RagdollRuntimeComponent or
// VehicleRuntimeComponent (AGENTS.md rule `write-owner`). Only engine/physics/src includes this header, so other
// modules read physics simulation state and command it with requests (CharacterJumpRequest, ...).
struct PhysicsWriteKey {};
inline constexpr PhysicsWriteKey PhysicsWrite{};

// The writable physics state of an entity with its input component (CharacterController -> CharacterRuntime, Ragdoll
// -> RagdollRuntime, Vehicle -> VehicleRuntime), or nullptr without it. PhysicsWorld::SyncFromWorld adds the missing
// ones every tick; this also covers a public PhysicsWorld call made before that.
template <world::ReflectableComponent RuntimeType, world::ReflectableComponent InputType>
[[nodiscard]] RuntimeType* RuntimeOf(world::World& TargetWorld, world::EntityId Entity) {
    if (!TargetWorld.Has<InputType>(Entity)) {
        return nullptr;
    }
    return &TargetWorld.GetOrAdd<RuntimeType>(PhysicsWrite, Entity);
}

}  // namespace plana::physics
