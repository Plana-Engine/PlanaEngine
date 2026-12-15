#pragma once

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemWorld.h"

namespace plana::anim {

using SkeletonDebugDrawWorld = world::SystemWorld<
    world::Reads<
        world::DebugDrawParams,
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        SkinnedMeshComponent,
        SkinnedMeshRuntimeComponent,
        LeaderPoseComponent,
        FootPlacementRuntimeComponent>,
    world::Writes<world::DebugDrawBuffer, asset::AssetManager>>;

void EmitSkeletonDebugDraw(SkeletonDebugDrawWorld& ActiveWorld);

}  // namespace plana::anim
