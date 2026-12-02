#pragma once

#include <string_view>

#include "plana/anim/AnimationSystem.h"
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

// FrameStage::PrePhysics: Transfers extracted Root Motion translation & yaw deltas into Physics/ECS.
void HandOffRootMotionToPhysics(world::World& ActiveWorld, anim::AnimationSystem& Anim);

// FrameStage::PrePhysics: Activates 11-limb Jolt Ragdolls whose RagdollComponent::TriggerRequested is set
// (by game systems, DevTools or agent RPC), applying RagdollComponent::PendingImpulseNs. Deciding when a hit
// should knock a character down is game logic (e.g. vehicle_sandbox.ragdoll_impact), not the engine's.
void ActivateRequestedRagdolls(
    world::World& ActiveWorld,
    physics::PhysicsWorld& Physics,
    const anim::AnimationSystem& Anim
);

// FrameStage::PostPhysics: Syncs Character/Ragdoll states to Animator, transfers active ragdoll
// limb world poses, and solves physics-raycast Foot Placement IK.
void SyncPostPhysicsHumanoidState(
    world::World& ActiveWorld,
    physics::PhysicsWorld& Physics,
    anim::AnimationSystem& Anim,
    asset::AssetManager& Assets,
    f32 StepDtSeconds,
    bool WaitForAssets,
    bool DrawHumanoidDebug
);

// RenderSync: Emits humanoid skeleton bones, bone sockets, and active Foot IK targets/normals.
void EmitHumanoidSkeletonDebugDraw(
    world::World& ActiveWorld,
    const anim::AnimationSystem& Anim,
    asset::AssetManager& Assets
);

}  // namespace plana::runtime
