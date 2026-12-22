#pragma once

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemWorld.h"

namespace plana::gameplay {

using SkeletonDebugDrawWorld = world::SystemWorld<
    world::Reads<
        world::DebugDrawParams,
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        anim::SkinnedMeshComponent,
        anim::SkinnedMeshRuntimeComponent,
        anim::LeaderPoseComponent,
        anim::FootPlacementRuntimeComponent>,
    world::Writes<world::DebugDrawBuffer, asset::AssetManager>>;

void EmitSkeletonDebugDraw(SkeletonDebugDrawWorld& ActiveWorld);

}  // namespace plana::gameplay
