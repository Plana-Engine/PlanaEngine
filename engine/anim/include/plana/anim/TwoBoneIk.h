#pragma once

#include <span>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/AssetTypes.h"

namespace plana::anim {

void ComputeModelAndSkinningMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices,
    std::vector<core::Mat4>& OutSkinningMatrices
);

void ComputeModelAndSkinningMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices,
    std::vector<core::Mat4>& OutSkinningMatrices,
    std::vector<u8>& ScratchVisitState
);

// Analytic deterministic 2-bone IK solver (law of cosines + pole-vector plane alignment + optional
// ankle/hand end-joint orientation) for limb ground/hand placement.
[[nodiscard]] bool SolveTwoBoneIk(
    const asset::SkeletonAssetData& Skeleton,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    const TwoBoneIkTarget& Target,
    std::vector<u8>* OptionalVisitScratch = nullptr
);

[[nodiscard]] bool SolveLookAtIk(
    const asset::SkeletonAssetData& Skeleton,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    const LookAtIkTarget& Target,
    std::vector<u8>* OptionalVisitScratch = nullptr
);

}  // namespace plana::anim
