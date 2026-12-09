#pragma once

#include <string_view>

#include "plana/anim/AnimationEngine.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Types.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/World.h"

namespace plana::runtime {

// Verifies whether a skinned part mesh is content-hash compatible with an owner entity's skeleton.
[[nodiscard]] bool IsPartMeshCompatibleWithSkeleton(
    const asset::AssetManager& Assets,
    std::string_view PartMeshLogicalPath,
    std::string_view OwnerSkeletonLogicalPath
);

// SystemStage::PrePhysics: Sends the animation's root motion and turn of the last tick to the character
// (CharacterRootMotionRequest / CharacterAnimationTurnRequest), or moves an entity without a character directly.
void HandOffRootMotionToPhysics(world::World& ActiveWorld);

// SystemStage::PrePhysics: Takes RagdollActivateRequest (from game systems, DevTools or agent RPC): activates the
// 11-limb Jolt Ragdoll with the impulse, or pushes one already active. Deciding when a hit should knock a character
// down is game logic (e.g. a car hitting a pedestrian), not the engine's.
void ActivateRequestedRagdolls(world::World& ActiveWorld, physics::PhysicsWorld& Physics);

// SystemStage::PostPhysics: Syncs Character/Ragdoll states to Animator, transfers active ragdoll
// limb world poses, and solves physics-raycast Foot Placement IK.
void SyncPostPhysicsHumanoidState(
    world::World& ActiveWorld,
    physics::PhysicsWorld& Physics,
    anim::AnimationEngine& Animation,
    asset::AssetManager& Assets,
    f32 StepDeltaSec,
    bool WaitForAssets,
    bool DrawHumanoidDebug
);

// RenderSync: Emits humanoid skeleton bones, bone sockets, and active Foot IK targets/normals.
void EmitHumanoidSkeletonDebugDraw(world::World& ActiveWorld, asset::AssetManager& Assets);

// RenderSync: per character, for tuning locomotion by eye (RenderTuningParams::DrawLocomotionDebug): the move input
// (blue arrow from the capsule), motion matching's predicted path (green) and the playing clip's own path (orange),
// the line from the capsule to the shown body root (white), pinned feet (red) and foot IK targets (yellow).
void EmitLocomotionDebugDraw(world::World& ActiveWorld);

}  // namespace plana::runtime
