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

void ComputeSkinningMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const core::Mat4> ModelMatrices,
    std::vector<core::Mat4>& OutSkinningMatrices
);

void ComputeModelAndSkinningMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices,
    std::vector<core::Mat4>& OutSkinningMatrices
);

void SolveTwoBoneIk(
    const asset::SkeletonAssetData& Skeleton,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    const TwoBoneIkTarget& Target
);

void SolveLookAtIk(
    const asset::SkeletonAssetData& Skeleton,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    const LookAtIkTarget& Target
);

}  // namespace plana::anim
