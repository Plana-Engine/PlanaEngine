#pragma once

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemWorld.h"

namespace plana::anim {

// What anim.skeleton_debug_draw reads: shown skinned meshes, their poses and foot targets.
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

// anim.skeleton_debug_draw (Extract), with world::DebugDrawParams::HumanoidSkeleton on: humanoid skeleton bones, bone
// sockets, and active foot IK targets and normals.
void EmitSkeletonDebugDraw(SkeletonDebugDrawWorld& ActiveWorld);

}  // namespace plana::anim
