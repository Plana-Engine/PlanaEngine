#pragma once

#include <span>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/world/SkinningPalette.h"
#include "plana/world/World.h"

namespace plana::anim {

struct AnimationWriteKey;
struct SkinnedMeshComponent;
struct LeaderPoseComponent;

struct SkinnedMeshRuntimeComponent {
    using WriteKey = AnimationWriteKey;
    using RuntimeOf = SkinnedMeshComponent;

    bool ShowsLeaderPose = false;
    // So small on screen that its fine motion cannot be seen.
    bool LooksSmall = false;
    asset::HumanoidAvatarPtr Avatar;
    std::vector<JointLocalTransform> LocalPoses;
    std::vector<core::Mat4> ModelSpaceMatrices;
    world::SkinningPalette SkinningMatrices;
    std::vector<ActiveMorphWeightEntry> MorphWeights;
    std::vector<ActiveMorphWeightEntry> PreviousMorphWeights;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

template <typename SourceType>
[[nodiscard]] world::EntityId FindPoseOwner(const SourceType& Source, world::EntityId Entity) noexcept {
    // The limit ends a ring of followers, which has no pose to show.
    constexpr i32 MaxLeaders = 8;
    world::EntityId Owner = Entity;
    for (i32 Followed = 0; Followed < MaxLeaders; ++Followed) {
        const auto* Shown = Source.template TryGet<SkinnedMeshRuntimeComponent>(Owner);
        const auto* Follower = Source.template TryGet<LeaderPoseComponent>(Owner);
        if (Shown == nullptr || Follower == nullptr || !Shown->ShowsLeaderPose) {
            break;
        }
        const world::EntityId Leader = Source.Resolve(Follower->Leader);
        if (!Leader.IsValid()) {
            break;
        }
        Owner = Leader;
    }
    return Owner;
}

template <typename SourceType>
[[nodiscard]] const SkinnedMeshRuntimeComponent* FindShownPose(
    const SourceType& Source,
    world::EntityId Entity
) noexcept {
    return Source.template TryGet<SkinnedMeshRuntimeComponent>(FindPoseOwner(Source, Entity));
}

template <typename SourceType>
[[nodiscard]] std::span<const core::Mat4> FindSkinningPalette(
    const SourceType& Source,
    world::EntityId Entity
) noexcept {
    const SkinnedMeshRuntimeComponent* Shown = FindShownPose(Source, Entity);
    return Shown != nullptr ? std::span<const core::Mat4>(Shown->SkinningMatrices.Get())
                            : std::span<const core::Mat4>{};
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
