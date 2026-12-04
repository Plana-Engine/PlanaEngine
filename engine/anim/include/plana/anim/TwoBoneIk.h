#pragma once

#include <span>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/AssetTypes.h"

namespace plana::anim {

// Recomputes model-space and skinning matrices from local joint TRS poses for any valid DAG/tree
// joint ordering.
void ComputeModelAndSkinningMatrices(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices,
    std::vector<core::Mat4>& OutSkinningMatrices
);

// Zero-allocation overload reusing caller-provided VisitState scratch buffer.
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

// Clamped-cone multi-bone Look-At IK solver distributing aim across UpperChest, Neck, Head, & Eyes.
[[nodiscard]] bool SolveLookAtIk(
    const asset::SkeletonAssetData& Skeleton,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    const LookAtIkTarget& Target,
    std::vector<u8>* OptionalVisitScratch = nullptr
);

}  // namespace plana::anim
