#pragma once

#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"

namespace plana::world {

using TransformSyncWorld = SystemWorld<
    Reads<TransformComponent, ChildOfComponent, BoneSocketRuntimeComponent, VisibilityComponent>,
    Writes<GlobalTransformComponent, GlobalVisibilityComponent>>;

void SyncTransforms(TransformSyncWorld TargetWorld);

}  // namespace plana::world
