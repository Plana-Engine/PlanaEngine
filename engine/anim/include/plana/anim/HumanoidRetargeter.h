#pragma once

#include <memory>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/anim/ArmClearance.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"

namespace plana::anim {

struct RetargetJointMap {
    bool IsMapped = false;
    bool IsHips = false;
    i32 SourceJointIndex = -1;
    core::Quat SourceInverseTPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Quat TargetTPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

struct RetargetRigPair {
    bool IsIdentityPassThrough = false;
    f32 HipsHeightScale = 1.0f;
    core::Vec3 SourceHipsBindModelPosition{0.0f, 0.94f, 0.0f};
    core::Vec3 TargetHipsBindModelPosition{0.0f, 0.94f, 0.0f};
    std::vector<RetargetJointMap> TargetJoints;
    ArmClearanceRig ArmClearance;
};

using RetargetRigPairPtr = std::shared_ptr<const RetargetRigPair>;

[[nodiscard]] RetargetRigPair BuildRetargetRigPair(
    const asset::SkeletonAssetData* OptionalSourceSkeleton,
    const asset::HumanoidAvatarData& SourceAvatar,
    const asset::SkeletonAssetData& TargetSkeleton,
    const asset::HumanoidAvatarData& TargetAvatar
);

void SampleClipRetargeted(
    const asset::SkeletonAssetData& TargetSkeleton,
    const asset::AnimationAssetData& Clip,
    const asset::SkeletonAssetData* OptionalSourceSkeleton,
    const RetargetRigPair* OptionalRigPair,
    f32 TimeSec,
    bool Looping,
    std::vector<JointLocalTransform>& OutLocalPoses,
    AnimationWorkerScratch& Scratch,
    std::vector<ActiveMorphWeightEntry>* OptionalOutMorphWeights = nullptr
);

}  // namespace plana::anim
