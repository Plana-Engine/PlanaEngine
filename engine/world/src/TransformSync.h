#pragma once

#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"

namespace plana::world {

// What world.sync_transforms reads and writes: every entity's world pose and visibility from its own and its parents'.
using TransformSyncWorld = SystemWorld<
    Reads<TransformComponent, ChildOfComponent, BoneSocketRuntimeComponent, VisibilityComponent>,
    Writes<GlobalTransformComponent, GlobalVisibilityComponent>>;

// Resolves parent chains up to World::MaxTransformParentDepth deterministically, each parent before its children. An
// entity whose parent is missing, too deep or part of a cycle is placed as a root (its Transform is world). World keeps
// a GlobalTransform and GlobalVisibility on every entity with a Transform (World::MatchGlobalTransform).
void SyncTransforms(TransformSyncWorld TargetWorld);

}  // namespace plana::world
