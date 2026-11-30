#pragma once

#include <memory>
#include <vector>

#include "plana/anim/AnimTypes.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"

namespace plana::anim {

struct RetargetJointMap {
    bool IsMapped = false;
    bool IsHips = false;
    i32 SourceJointIndex = -1;
    core::Quat SourceInvTPoseModelRot{1.0f, 0.0f, 0.0f, 0.0f};
    core::Quat TargetTPoseModelRot{1.0f, 0.0f, 0.0f, 0.0f};
};

struct RetargetRigPair {
    bool IsIdentityPassThrough = true;
    f32 HipsHeightScale = 1.0f;
    core::Vec3 SourceHipsBindModelPos{0.0f, 0.94f, 0.0f};
    core::Vec3 TargetHipsBindModelPos{0.0f, 0.94f, 0.0f};
    std::vector<u32> TargetEvalOrder;
    std::vector<RetargetJointMap> TargetJoints;
};

using RetargetRigPairPtr = std::shared_ptr<const RetargetRigPair>;

[[nodiscard]] RetargetRigPair BuildRetargetRigPair(
    const asset::SkeletonAssetData* OptionalSourceSkeleton,
    const asset::HumanoidAvatarData& SourceAvatar,
    const asset::SkeletonAssetData& TargetSkeleton,
    const asset::HumanoidAvatarData& TargetAvatar
);

// Samples a clip onto TargetSkeleton, automatically performing T-Pose rotational + hip-height
// retargeting when SourceAvatar/SourceSkeleton differs from TargetSkeleton, and optionally
// extracting animated MorphWeights channels.
void SampleClipRetargeted(
    const asset::SkeletonAssetData& TargetSkeleton,
    const asset::AnimationAssetData& Clip,
    const asset::SkeletonAssetData* OptionalSourceSkeleton,
    const RetargetRigPair* OptionalRigPair,
    f32 TimeSeconds,
    bool Looping,
    std::vector<JointLocalTransform>& OutLocalPoses,
    AnimWorkerScratch& Scratch,
    std::vector<ActiveMorphWeightEntry>* OptionalOutMorphWeights = nullptr
);

}  // namespace plana::anim
