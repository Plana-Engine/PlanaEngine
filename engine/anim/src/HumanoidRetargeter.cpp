#include "plana/anim/HumanoidRetargeter.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "AnimationEvaluation.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/ClipChannels.h"
#include "plana/anim/TwoBoneIk.h"

namespace plana::anim {

namespace {

void SampleMorphWeightChannels(
    const asset::AnimationAssetData& Clip,
    f32 TimeSec,
    bool Looping,
    std::vector<ActiveMorphWeightEntry>& OutMorphWeights
) {
    OutMorphWeights.clear();
    const f32 EvaluationTime = ResolveClipTime(Clip, TimeSec, Looping);

    for (const asset::AnimationChannelBinaryDescription& Ch : Clip.Channels) {
        if (Ch.TargetProperty != asset::AnimationTargetProperty::MorphWeights) {
            continue;
        }
        const u32 Arity = std::max<u32>(1u, Ch.ValueArity);
        const std::optional<std::span<const f32>> Times = FindChannelTimes(Clip, Ch, Arity);
        if (!Times) {
            continue;
        }
        const auto [Frame0, Frame1, Alpha] = FindClipKeySegment(*Times, EvaluationTime, Ch.Interpolation);

        std::string MeshPath;
        if ((Ch.ChannelFlags & asset::AnimationChannelFlags::HasTargetName) != 0 &&
            Ch.TargetNameIndex < Clip.ChannelTargetNames.size()) {
            MeshPath = Clip.ChannelTargetNames[Ch.TargetNameIndex];
        }

        const u32 Base0 = Ch.FirstValueIndex + Frame0 * Arity;
        const u32 Base1 = Ch.FirstValueIndex + Frame1 * Arity;
        for (u32 MIndex = 0; MIndex < Arity; ++MIndex) {
            const f32 W0 = Clip.KeyframeValues[Base0 + MIndex];
            const f32 W1 = Clip.KeyframeValues[Base1 + MIndex];
            const f32 Weight = glm::mix(W0, W1, Alpha);
            if (std::abs(Weight) > 1e-4f) {
                OutMorphWeights.push_back(
                    ActiveMorphWeightEntry{
                        .MeshLogicalPath = MeshPath,
                        .MorphTargetName = {},
                        .MorphTargetIndex = static_cast<i32>(MIndex),
                        .Weight = Weight,
                    }
                );
            }
        }
    }
}

[[nodiscard]] std::optional<core::Vec3> FindHipsBindPosition(
    const asset::SkeletonAssetData* OptionalSkeleton,
    const asset::HumanoidAvatarData& Avatar
) {
    const i32 Hips = Avatar.FindJointIndex(asset::HumanoidBoneId::Hips);
    if (OptionalSkeleton == nullptr || !IsValidJointIndex(Hips, OptionalSkeleton->Joints.size())) {
        return std::nullopt;
    }
    std::vector<core::Mat4> BindMatrices;
    asset::ComputeSkeletonBindModelMatrices(*OptionalSkeleton, BindMatrices);
    return core::Vec3{BindMatrices[static_cast<usize>(Hips)][3]};
}

[[nodiscard]] core::Quat ComputeArmSpread(asset::HumanoidBoneId Bone, f32 SpreadDeg) {
    using enum asset::HumanoidBoneId;
    const auto IsInArm = [Bone](
                             asset::HumanoidBoneId UpperArm,
                             asset::HumanoidBoneId LowerArm,
                             asset::HumanoidBoneId Hand,
                             asset::HumanoidBoneId FirstFingerBone,
                             asset::HumanoidBoneId LastFingerBone
                         ) {
        return Bone == UpperArm || Bone == LowerArm || Bone == Hand ||
            (Bone >= FirstFingerBone && Bone <= LastFingerBone);
    };
    if (IsInArm(LeftUpperArm, LeftLowerArm, LeftHand, LeftThumbMetacarpal, LeftLittleDistal)) {
        return glm::angleAxis(glm::radians(SpreadDeg), core::Axis::Forward);
    }
    if (IsInArm(RightUpperArm, RightLowerArm, RightHand, RightThumbMetacarpal, RightLittleDistal)) {
        return glm::angleAxis(glm::radians(-SpreadDeg), core::Axis::Forward);
    }
    return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
}

[[nodiscard]] std::optional<f32> FindLegLength(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData& Avatar
) {
    return MeasureLegLength(
        Skeleton,
        Avatar.FindJointIndex(asset::HumanoidBoneId::LeftUpperLeg),
        Avatar.FindJointIndex(asset::HumanoidBoneId::LeftLowerLeg),
        Avatar.FindJointIndex(asset::HumanoidBoneId::LeftFoot)
    );
}

}  // namespace

RetargetRigPair BuildRetargetRigPair(
    const asset::SkeletonAssetData* OptionalSourceSkeleton,
    const asset::HumanoidAvatarData& SourceAvatar,
    const asset::SkeletonAssetData& TargetSkeleton,
    const asset::HumanoidAvatarData& TargetAvatar
) {
    RetargetRigPair Pair{};
    const usize TargetJointCount = TargetSkeleton.Joints.size();
    Pair.TargetJoints.resize(TargetJointCount);

    if (OptionalSourceSkeleton != nullptr && OptionalSourceSkeleton->ContentHash.IsValid() &&
        OptionalSourceSkeleton->ContentHash == TargetSkeleton.ContentHash) {
        Pair.IsIdentityPassThrough = true;
        return Pair;
    }

    const f32 SafeSourceHips = std::max(0.15f, SourceAvatar.ReferenceHipsHeightM);
    const f32 SafeTargetHips = std::max(0.15f, TargetAvatar.ReferenceHipsHeightM);
    const std::optional<f32> SourceLegM =
        OptionalSourceSkeleton != nullptr ? FindLegLength(*OptionalSourceSkeleton, SourceAvatar) : std::nullopt;
    const std::optional<f32> TargetLegM = FindLegLength(TargetSkeleton, TargetAvatar);
    if (SourceLegM && TargetLegM) {
        Pair.LegLengthScale = std::clamp(*TargetLegM / *SourceLegM, 0.2f, 5.0f);
    }

    Pair.TargetHipsBindModelPosition =
        FindHipsBindPosition(&TargetSkeleton, TargetAvatar).value_or(core::Vec3{0.0f, SafeTargetHips, 0.0f});
    Pair.SourceHipsBindModelPosition =
        FindHipsBindPosition(OptionalSourceSkeleton, SourceAvatar).value_or(core::Vec3{0.0f, SafeSourceHips, 0.0f});

    for (usize BoneIndex = 0; BoneIndex < asset::HumanoidBoneCount; ++BoneIndex) {
        const asset::HumanoidBoneMapping& SourceMap = SourceAvatar.Bones[BoneIndex];
        const asset::HumanoidBoneMapping& TargetMap = TargetAvatar.Bones[BoneIndex];
        if (!SourceMap.IsMapped() || !IsValidJointIndex(TargetMap.JointIndex, TargetJointCount)) {
            continue;
        }
        if (OptionalSourceSkeleton != nullptr &&
            !IsValidJointIndex(SourceMap.JointIndex, OptionalSourceSkeleton->Joints.size())) {
            continue;
        }

        RetargetJointMap& Destination = Pair.TargetJoints[static_cast<usize>(TargetMap.JointIndex)];
        Destination.IsMapped = true;
        Destination.IsHips = (static_cast<asset::HumanoidBoneId>(BoneIndex) == asset::HumanoidBoneId::Hips);
        Destination.SourceJointIndex = SourceMap.JointIndex;
        Destination.SourceInverseTPoseModelRotation = glm::normalize(glm::inverse(SourceMap.TPoseModelRotation));
        Destination.TargetTPoseModelRotation = glm::normalize(
            ComputeArmSpread(static_cast<asset::HumanoidBoneId>(BoneIndex), TargetAvatar.ArmSpreadDeg) *
            TargetMap.TPoseModelRotation
        );
    }

    return Pair;
}

void SampleClipRetargeted(
    const asset::SkeletonAssetData& TargetSkeleton,
    const asset::AnimationAssetData& Clip,
    const asset::SkeletonAssetData* OptionalSourceSkeleton,
    const RetargetRigPair* OptionalRigPair,
    f32 TimeSec,
    bool Looping,
    std::vector<JointLocalTransform>& OutLocalPoses,
    AnimationWorkerScratch& Scratch,
    std::vector<ActiveMorphWeightEntry>* OptionalOutMorphWeights
) {
    if (OptionalOutMorphWeights != nullptr) {
        SampleMorphWeightChannels(Clip, TimeSec, Looping, *OptionalOutMorphWeights);
    }

    if (OptionalRigPair == nullptr || OptionalRigPair->IsIdentityPassThrough || OptionalSourceSkeleton == nullptr) {
        SampleAnimationClip(TargetSkeleton, Clip, TimeSec, Looping, OutLocalPoses);
        return;
    }

    Scratch.SampledRetargetedClip = true;
    SampleAnimationClip(*OptionalSourceSkeleton, Clip, TimeSec, Looping, Scratch.SourceLocalPose);
    ComputeModelMatrices(*OptionalSourceSkeleton, Scratch.SourceLocalPose, Scratch.SourceModelMatrices);

    const usize TargetJointCount = TargetSkeleton.Joints.size();
    InitializeBindPose(TargetSkeleton, OutLocalPoses);

    Scratch.TargetModelRotations.assign(TargetJointCount, core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    Scratch.TargetModelScales.assign(TargetJointCount, core::Vec3{1.0f, 1.0f, 1.0f});

    for (usize JIndex = 0; JIndex < TargetJointCount; ++JIndex) {
        const asset::SkeletonJointDescription& TargetJoint = TargetSkeleton.Joints[JIndex];
        const bool HasParent = IsValidJointIndex(TargetJoint.ParentIndex, TargetJointCount);
        const core::Quat ParentModelRotation = HasParent
            ? Scratch.TargetModelRotations[static_cast<usize>(TargetJoint.ParentIndex)]
            : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        const core::Vec3 ParentModelScale = HasParent
            ? Scratch.TargetModelScales[static_cast<usize>(TargetJoint.ParentIndex)]
            : core::Vec3{1.0f, 1.0f, 1.0f};
        Scratch.TargetModelScales[JIndex] = ParentModelScale * OutLocalPoses[JIndex].Scale;

        const RetargetJointMap& Map = OptionalRigPair->TargetJoints[JIndex];
        if (Map.IsMapped && IsValidJointIndex(Map.SourceJointIndex, Scratch.SourceModelMatrices.size())) {
            const auto SourceU = static_cast<usize>(Map.SourceJointIndex);
            const core::Quat SourceAnimationModelRotation = core::ExtractRotation(Scratch.SourceModelMatrices[SourceU]);
            const core::Quat DeltaFromTPose =
                glm::normalize(SourceAnimationModelRotation * Map.SourceInverseTPoseModelRotation);
            const core::Quat TargetAnimationModelRotation =
                glm::normalize(DeltaFromTPose * Map.TargetTPoseModelRotation);

            OutLocalPoses[JIndex].Rotation =
                glm::normalize(glm::inverse(ParentModelRotation) * TargetAnimationModelRotation);
            Scratch.TargetModelRotations[JIndex] = TargetAnimationModelRotation;

            if (Map.IsHips) {
                const core::Vec3 SourceHipsPosition{Scratch.SourceModelMatrices[SourceU][3]};
                const core::Vec3 ScaledDelta = (SourceHipsPosition - OptionalRigPair->SourceHipsBindModelPosition) *
                    OptionalRigPair->LegLengthScale;
                const core::Vec3 DesiredModelPosition = OptionalRigPair->TargetHipsBindModelPosition + ScaledDelta;
                if (!HasParent) {
                    OutLocalPoses[JIndex].Translation = DesiredModelPosition;
                } else {
                    OutLocalPoses[JIndex].Translation = TargetJoint.BindTranslation +
                        ((glm::inverse(ParentModelRotation) * ScaledDelta) * SafeInverseScale(ParentModelScale));
                }
            }
        } else {
            Scratch.TargetModelRotations[JIndex] = glm::normalize(ParentModelRotation * OutLocalPoses[JIndex].Rotation);
        }
    }
}

}  // namespace plana::anim
