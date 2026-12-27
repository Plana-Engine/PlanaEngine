#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/anim/HumanoidRetargeter.h"
#include "plana/anim/MmdRigSolver.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/EntityRef.h"

namespace plana::anim {

struct AnimationWriteKey;
struct ResolvedGraphClips;

struct RetargetPairKey {
    core::Uuid SourceSkeletonHash{};
    core::Uuid TargetSkeletonHash{};
    asset::HumanoidAvatarPtr SourceAvatar;
    asset::HumanoidAvatarPtr TargetAvatar;

    bool operator==(const RetargetPairKey&) const noexcept = default;
};

struct RetargetPairKeyHasher {
    [[nodiscard]] usize operator()(const RetargetPairKey& Key) const noexcept {
        const core::UuidHasher Hasher{};
        const std::hash<const asset::HumanoidAvatarData*> AvatarHasher{};
        usize Hash = Hasher(Key.SourceSkeletonHash);
        for (const usize Part :
             {Hasher(Key.TargetSkeletonHash),
              AvatarHasher(Key.SourceAvatar.get()),
              AvatarHasher(Key.TargetAvatar.get())}) {
            Hash ^= Part + 0x9E3779B97F4A7C15ULL + (Hash << 6u) + (Hash >> 2u);
        }
        return Hash;
    }
};

struct ClipLeaseSlot {
    std::string Path;
    asset::AnimationLease Lease;
    std::string SourceAvatarPath;
    asset::HumanoidAvatarPtr SourceAvatar;
    std::string SourceSkeletonPath;
    asset::SkeletonLease SourceSkeletonLease;
    RetargetPairKey RigPairKey;
    RetargetRigPairPtr RigPair;
    bool RetargetFailureLogged = false;
};

struct CachedHumanoidJoints {
    bool Resolved = false;
    bool HasHipsTPose = false;
    bool HasHeadTPose = false;
    core::Quat HipsTPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Quat HeadTPoseModelRotation{1.0f, 0.0f, 0.0f, 0.0f};
    i32 Hips = -1;
    i32 Spine = -1;
    i32 Chest = -1;
    i32 UpperChest = -1;
    i32 Neck = -1;
    i32 Head = -1;
    i32 LeftEye = -1;
    i32 RightEye = -1;
    i32 LeftThigh = -1;
    i32 LeftCalf = -1;
    i32 LeftFoot = -1;
    i32 LeftToes = -1;
    i32 RightThigh = -1;
    i32 RightCalf = -1;
    i32 RightFoot = -1;
    i32 RightToes = -1;
    i32 LeftUpperArm = -1;
    i32 LeftLowerArm = -1;
    i32 LeftHand = -1;
    i32 RightUpperArm = -1;
    i32 RightLowerArm = -1;
    i32 RightHand = -1;

    // Of the bind pose, in model space.
    f32 LegLengthM = 0.0f;
    f32 AnkleHeightM = 0.0f;
    f32 BallHeightM = 0.0f;
};

// What the animation looked up or worked out for one entity, kept from tick to tick.
struct AnimationCacheRuntimeComponent {
    using WriteKey = AnimationWriteKey;
    using RuntimeOf = SkinnedMeshComponent;

    AnimatorComponent DrivenAnimator;
    AnimationClipPlayerComponent DrivenClipPlayer;

    std::string LastActiveClipPath;
    std::string LastLandingClipPath;

    std::weak_ptr<const asset::AnimationAssetData> RootYawBaseClip;
    std::weak_ptr<const RetargetRigPair> RootYawBaseRigPair;
    bool RootYawBaseValid = false;
    f32 RootYawBaseRad = 0.0f;

    CachedHumanoidJoints Joints{};
    std::string SkeletonPath;
    std::string CachedAvatarPath;
    asset::SkeletonLease SkeletonLease;
    asset::SkeletonAssetPtr Skeleton;
    f32 SkeletonSizeM = 0.0f;  // longest side of the box around the bind pose's joints
    asset::HumanoidAvatarPtr Avatar;

    world::EntityRef Leader{};
    ClipLeaseSlot PlayerClipLease{};
    ClipLeaseSlot OverrideClipLease{};
    ClipLeaseSlot UpperBodyClipLease{};
    std::shared_ptr<ResolvedGraphClips> GraphClips;

    std::vector<f32> LastBlendWeights2D;
    bool ReportedBrokenPose = false;

    std::vector<ActiveMorphWeightEntry> ClipMorphs;
    std::vector<AnimationNotifyMessage> LocalNotifies;

    SpringBoneRig SpringRig;
    asset::HumanoidAvatarPtr SpringRigAvatar;
    asset::SkeletonAssetPtr SpringRigSkeleton;
    u32 SpringRigMaxJoints = 0;

    std::vector<u32> AppendsAboveHumanoidBones;
    MmdSolveStats MmdStats{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::anim
