#pragma once

#include <span>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/world/World.h"

namespace plana::anim {

// Defined in engine/anim/src only (AnimatorRuntimeComponent.h declares it too).
struct AnimationWriteKey;
// The game component this one follows (AnimationComponents.h).
struct SkeletalMeshComponent;

// What the animation of one SkeletalMesh entity shows this tick, for the modules that draw or follow it (render
// extraction, ragdoll activation, foot IK, camera targets): the pose, its joint and skinning matrices, morph weights
// and the humanoid avatar the pose was made for. Runtime only: never saved to scenes, kept across scene hot reloads.
// anim.prepare adds it to every SkeletalMesh entity (and removes it with the SkeletalMesh); the anim systems write it.
// The carried state the next tick reads back is in AnimatorRuntimeComponent. Read it through the Find*() functions
// below, which follow a MasterPose follower to the entity whose pose it shows.
struct SkeletalMeshRuntimeComponent {
    // Only anim changes this component (AGENTS.md rule `write-owner`).
    using WriteKey = AnimationWriteKey;
    using RuntimeOf = SkeletalMeshComponent;

    // The entity shows its SkeletalMesh MasterPose's pose (skeletons compatible); its own fields below stay empty.
    bool UsesMasterPose = false;
    // Humanoid avatar of the skeleton (bone names, sockets); null until the skeleton has loaded.
    asset::HumanoidAvatarPtr Avatar;
    // Local joint pose of the last evaluation (while ragdoll-driven, the held pose) and its model-space joint matrices
    // (after IK and SpringBone). The model matrices are read back on the next tick by runtime systems (foot IK probes,
    // ragdoll activation, camera targets) before the animation systems run again.
    std::vector<JointLocalTransform> LocalPoses;
    std::vector<core::Mat4> ModelSpaceMatrices;
    // Model-space joint matrix times inverse bind matrix, per joint: the palette GPU skinning uses.
    std::vector<core::Mat4> SkinningMatrices;
    // Morph channel weights of this tick (clips and Expression presets), and of the tick before (motion vectors).
    std::vector<ActiveMorphWeightEntry> MorphWeights;
    std::vector<ActiveMorphWeightEntry> PreviousMorphWeights;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The entity whose pose Entity shows: its SkeletalMesh MasterPose when it follows one, otherwise Entity itself.
[[nodiscard]] world::EntityId FindPoseOwner(const world::World& World, world::EntityId Entity) noexcept;

// The pose Entity shows (its master's for a MasterPose follower); empty or null before its first evaluation.
[[nodiscard]] std::span<const core::Mat4> FindSkinningPalette(
    const world::World& World,
    world::EntityId Entity
) noexcept;
[[nodiscard]] std::span<const core::Mat4> FindModelSpaceMatrices(
    const world::World& World,
    world::EntityId Entity
) noexcept;
[[nodiscard]] const asset::HumanoidAvatarData* FindEntityAvatar(
    const world::World& World,
    world::EntityId Entity
) noexcept;
[[nodiscard]] std::span<const ActiveMorphWeightEntry> FindActiveMorphWeights(
    const world::World& World,
    world::EntityId Entity
) noexcept;
[[nodiscard]] std::span<const ActiveMorphWeightEntry> FindPreviousMorphWeights(
    const world::World& World,
    world::EntityId Entity
) noexcept;

}  // namespace plana::anim
