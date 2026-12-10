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
// The game components this one follows and the Find*() functions read (AnimationComponents.h).
struct SkinnedMeshComponent;
struct LeaderPoseComponent;

// What the animation of one SkinnedMesh entity shows this tick, for the modules that draw or follow it (render
// extraction, ragdoll activation, foot IK, camera targets): the pose, its joint and skinning matrices, morph weights
// and the humanoid avatar the pose was made for. Runtime only: never saved to scenes, kept across scene hot reloads.
// anim.prepare adds it to every SkinnedMesh entity (and removes it with the SkinnedMesh); the anim systems write it.
// The carried state the next tick reads back is in AnimatorRuntimeComponent. Read it through the Find*() functions
// below, which follow a LeaderPose follower to the entity whose pose it shows.
struct SkinnedMeshRuntimeComponent {
    // Only anim changes this component (AGENTS.md rule `write-owner`).
    using WriteKey = AnimationWriteKey;
    using RuntimeOf = SkinnedMeshComponent;

    // The entity shows its LeaderPose Leader's pose (skeletons compatible); its own fields below stay empty.
    bool ShowsLeaderPose = false;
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

// The Find*() functions below take a World or a system view (world::SystemWorld) that reads SkinnedMeshRuntime and
// LeaderPose.

// The entity whose pose Entity shows: its LeaderPose Leader when it follows one, otherwise Entity itself.
template <typename SourceType>
[[nodiscard]] world::EntityId FindPoseOwner(const SourceType& Source, world::EntityId Entity) noexcept {
    const auto* Shown = Source.template TryGet<SkinnedMeshRuntimeComponent>(Entity);
    const auto* Follower = Source.template TryGet<LeaderPoseComponent>(Entity);
    if (Shown == nullptr || Follower == nullptr || !Shown->ShowsLeaderPose) {
        return Entity;
    }
    const world::EntityId Leader = Source.Resolve(Follower->Leader);
    return Leader.IsValid() ? Leader : Entity;
}

// The SkinnedMeshRuntime of the pose Entity shows (its leader's for a LeaderPose follower); null before its first
// evaluation.
template <typename SourceType>
[[nodiscard]] const SkinnedMeshRuntimeComponent* FindShownPose(
    const SourceType& Source,
    world::EntityId Entity
) noexcept {
    return Source.template TryGet<SkinnedMeshRuntimeComponent>(FindPoseOwner(Source, Entity));
}

// The pose Entity shows (its leader's for a LeaderPose follower); empty or null before its first evaluation.
template <typename SourceType>
[[nodiscard]] std::span<const core::Mat4> FindSkinningPalette(
    const SourceType& Source,
    world::EntityId Entity
) noexcept {
    const SkinnedMeshRuntimeComponent* Shown = FindShownPose(Source, Entity);
    return Shown != nullptr ? std::span<const core::Mat4>(Shown->SkinningMatrices) : std::span<const core::Mat4>{};
}
template <typename SourceType>
[[nodiscard]] std::span<const core::Mat4> FindModelSpaceMatrices(
    const SourceType& Source,
    world::EntityId Entity
) noexcept {
    const SkinnedMeshRuntimeComponent* Shown = FindShownPose(Source, Entity);
    return Shown != nullptr ? std::span<const core::Mat4>(Shown->ModelSpaceMatrices) : std::span<const core::Mat4>{};
}
template <typename SourceType>
[[nodiscard]] const asset::HumanoidAvatarData* FindEntityAvatar(
    const SourceType& Source,
    world::EntityId Entity
) noexcept {
    const SkinnedMeshRuntimeComponent* Shown = FindShownPose(Source, Entity);
    return Shown != nullptr ? Shown->Avatar.get() : nullptr;
}
template <typename SourceType>
[[nodiscard]] std::span<const ActiveMorphWeightEntry> FindActiveMorphWeights(
    const SourceType& Source,
    world::EntityId Entity
) noexcept {
    const SkinnedMeshRuntimeComponent* Shown = FindShownPose(Source, Entity);
    return Shown != nullptr ? std::span<const ActiveMorphWeightEntry>(Shown->MorphWeights)
                            : std::span<const ActiveMorphWeightEntry>{};
}
template <typename SourceType>
[[nodiscard]] std::span<const ActiveMorphWeightEntry> FindPreviousMorphWeights(
    const SourceType& Source,
    world::EntityId Entity
) noexcept {
    const SkinnedMeshRuntimeComponent* Shown = FindShownPose(Source, Entity);
    return Shown != nullptr ? std::span<const ActiveMorphWeightEntry>(Shown->PreviousMorphWeights)
                            : std::span<const ActiveMorphWeightEntry>{};
}

}  // namespace plana::anim
