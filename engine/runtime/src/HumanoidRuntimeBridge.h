#pragma once

#include <string>
#include <string_view>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::runtime {

// Verifies whether a skinned part mesh is content-hash compatible with an owner entity's skeleton.
[[nodiscard]] bool IsPartMeshCompatibleWithSkeleton(
    const asset::AssetManager& Assets,
    std::string_view PartMeshLogicalPath,
    std::string_view OwnerSkeletonLogicalPath
);

// The humanoid bridge between animation and physics (AGENTS.md rule `scheduled-systems`):
// - runtime.root_motion_handoff (PrePhysics): sends the animation's root motion and turn of the last tick to the
//   character (CharacterRootMotionRequest / CharacterAnimationTurnRequest), or moves an entity without a character.
// - runtime.ragdoll_activation (PrePhysics): takes RagdollActivateRequest (from game systems, DevTools or agent RPC)
//   and activates the 11-limb Jolt Ragdoll from the animated pose with the impulse, or pushes one already active.
//   Deciding when a hit should knock a character down is game logic (e.g. a car hitting a pedestrian), not the
//   engine's.
// - runtime.humanoid_post_physics (PostPhysics): sends character movement and posture, and the limb poses of active
//   ragdolls, to the animation, and solves physics-raycast Foot Placement IK (FootPlacementRuntimeComponent).
[[nodiscard]] core::Result<void> AddHumanoidSystems(world::SystemScheduler& Systems);

// What the humanoid debug drawing reads (runtime.render_extract): shown skinned meshes, their poses and foot targets.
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

}  // namespace plana::runtime
