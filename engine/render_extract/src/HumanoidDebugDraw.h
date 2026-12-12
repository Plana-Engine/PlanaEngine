#pragma once

// Humanoid debug drawing into the DebugDrawBuffer, run by render_extract.extract when RenderTuningParams asks for it.

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemWorld.h"

namespace plana::render_extract {

// What the humanoid debug drawing reads (render_extract.extract): shown skinned meshes, their poses and foot targets.
using LocomotionDebugDrawWorld = world::SystemWorld<
    world::Reads<
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        anim::AnimatorRuntimeComponent,
        anim::FootPlacementRuntimeComponent,
        physics::CharacterMoveInputComponent>,
    world::Writes<world::DebugDrawBuffer>>;
using HumanoidSkeletonDebugDrawWorld = world::SystemWorld<
    world::Reads<
        world::GlobalTransformComponent,
        world::GlobalVisibilityComponent,
        anim::SkinnedMeshComponent,
        anim::SkinnedMeshRuntimeComponent,
        anim::LeaderPoseComponent,
        anim::FootPlacementRuntimeComponent>,
    world::Writes<world::DebugDrawBuffer, asset::AssetManager>>;

// RenderSync: Emits humanoid skeleton bones, bone sockets, and active Foot IK targets/normals.
void EmitHumanoidSkeletonDebugDraw(HumanoidSkeletonDebugDrawWorld ActiveWorld);

// RenderSync: per character, for tuning locomotion by eye (RenderTuningParams::DrawLocomotionDebug): the move input
// (blue arrow from the capsule), motion matching's predicted path (green) and the playing clip's own path (orange),
// the line from the capsule to the shown body root (white), pinned feet (red) and foot IK targets (yellow).
void EmitLocomotionDebugDraw(LocomotionDebugDrawWorld ActiveWorld);

}  // namespace plana::render_extract
