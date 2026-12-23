#pragma once

#include <span>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/AssetTypes.h"

namespace plana::anim {

// A skeleton lists every parent before its children, so one pass over the joints is enough.
void ComputeModelMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices
);

void ComputeModelAndSkinningMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices,
    std::vector<core::Mat4>& OutSkinningMatrices
);

// The way the pelvis faces, so that a knee bends with a pelvis that is turned away from the entity's facing.
[[nodiscard]] core::Quat PelvisTurnFromBind(
    const asset::SkeletonAssetData& Skeleton,
    i32 ThighJoint,
    const std::vector<core::Mat4>& ModelMatrices
) noexcept;

void SolveTwoBoneIk(
    const asset::SkeletonAssetData& Skeleton,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    const TwoBoneIkTarget& Target
);

void SolveLookAtIk(
    const asset::SkeletonAssetData& Skeleton,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    const LookAtIkTarget& Target
);

}  // namespace plana::anim
