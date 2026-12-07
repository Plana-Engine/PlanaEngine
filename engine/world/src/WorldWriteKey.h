#pragma once

namespace plana::world {

// The key World asks for before it hands out a writable GlobalTransformComponent (AGENTS.md rule `write-owner`).
// Only engine/world/src includes this header: World::SyncTransforms is GlobalTransform's one writer, and everyone else
// reads it and moves an entity through its TransformComponent.
struct WorldWriteKey {};

}  // namespace plana::world
