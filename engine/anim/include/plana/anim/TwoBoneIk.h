#pragma once

#include <span>
#include <vector>

#include "plana/anim/AnimTypes.h"
#include "plana/asset/AssetTypes.h"

namespace plana::anim {

// Recomputes model-space and skinning matrices from local joint TRS poses for any valid DAG/tree
// joint ordering.
void ComputeModelAndSkinningMatrices(const asset::SkeletonAssetData& Skeleton,
                                     std::span<const JointLocalTransform> LocalPoses,
                                     std::vector<core::Mat4>& OutModelMatrices,
                                     std::vector<core::Mat4>& OutSkinningMatrices);

// Analytic deterministic 2-bone IK solver (law of cosines + pole-vector plane alignment) for limb
// ground/steering-wheel placement. Updates LocalPoses, ModelMatrices, and SkinningMatrices.
bool SolveTwoBoneIk(const asset::SkeletonAssetData& Skeleton,
                    std::vector<JointLocalTransform>& InOutLocalPoses,
                    std::vector<core::Mat4>& InOutModelMatrices,
                    std::vector<core::Mat4>& InOutSkinningMatrices, const TwoBoneIkTarget& Target);

}  // namespace plana::anim
