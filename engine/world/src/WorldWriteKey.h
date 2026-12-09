#pragma once

namespace plana::world {

// The key World asks for before it hands out a writable GlobalTransformComponent or GlobalVisibilityComponent
// (AGENTS.md rule `write-owner`). Only engine/world/src includes this header: World::SyncTransforms is their one
// writer, and everyone else reads them and moves or hides an entity through its TransformComponent or
// VisibilityComponent.
struct WorldWriteKey {};

}  // namespace plana::world
