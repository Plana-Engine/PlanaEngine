#include "plana/anim/HumanoidRetargeter.h"

#include <algorithm>
#include <cmath>
#include <span>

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
    if (Clip.Channels.empty()) {
        return;
    }

    const f32 EvaluationTime = ResolveClipTime(Clip, TimeSec, Looping);

    for (const asset::AnimationChannelBinaryDescription& Ch : Clip.Channels) {
        if (Ch.TargetProperty != asset::AnimationTargetProperty::MorphWeights || Ch.SampleCount == 0) {
            continue;
        }
        const u32 Arity = std::max<u32>(1u, Ch.ValueArity);
        if (static_cast<u64>(Ch.FirstTimeIndex) + Ch.SampleCount > Clip.KeyframeTimes.size() ||
            static_cast<u64>(Ch.FirstValueIndex) + static_cast<u64>(Ch.SampleCount) * Arity >
                Clip.KeyframeValues.size()) {
            continue;
        }

        const std::span<const f32> Times(Clip.KeyframeTimes.data() + Ch.FirstTimeIndex, Ch.SampleCount);
        const auto [Frame0, Frame1, Alpha] = FindClipKeySegment(Times, EvaluationTime, Ch.Interpolation);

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
            if (std::isfinite(Weight) && std::abs(Weight) > 1e-4f) {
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

    Pair.IsIdentityPassThrough = false;
    const f32 SafeSourceHips = std::max(0.15f, SourceAvatar.ReferenceHipsHeightM);
    const f32 SafeTargetHips = std::max(0.15f, TargetAvatar.ReferenceHipsHeightM);
    Pair.HipsHeightScale = std::clamp(SafeTargetHips / SafeSourceHips, 0.2f, 5.0f);

    std::vector<core::Mat4> TargetBindMatrices;
    asset::ComputeSkeletonBindModelMatrices(TargetSkeleton, TargetBindMatrices);
    if (const i32 TargetHips = TargetAvatar.FindJointIndex(asset::HumanoidBoneId::Hips);
        IsValidJointIndex(TargetHips, TargetBindMatrices.size())) {
        Pair.TargetHipsBindModelPosition = core::Vec3{TargetBindMatrices[static_cast<usize>(TargetHips)][3]};
    } else {
        Pair.TargetHipsBindModelPosition = core::Vec3{0.0f, SafeTargetHips, 0.0f};
    }

    if (OptionalSourceSkeleton != nullptr) {
        std::vector<core::Mat4> SourceBindMatrices;
        asset::ComputeSkeletonBindModelMatrices(*OptionalSourceSkeleton, SourceBindMatrices);
        if (const i32 SourceHips = SourceAvatar.FindJointIndex(asset::HumanoidBoneId::Hips);
            IsValidJointIndex(SourceHips, SourceBindMatrices.size())) {
            Pair.SourceHipsBindModelPosition = core::Vec3{SourceBindMatrices[static_cast<usize>(SourceHips)][3]};
        } else {
            Pair.SourceHipsBindModelPosition = core::Vec3{0.0f, SafeSourceHips, 0.0f};
        }
    } else {
        Pair.SourceHipsBindModelPosition = core::Vec3{0.0f, SafeSourceHips, 0.0f};
    }

    for (usize BoneIndex = 0; BoneIndex < asset::HumanoidBoneCount; ++BoneIndex) {
        const asset::HumanoidBoneMapping& SourceMap = SourceAvatar.Bones[BoneIndex];
        const asset::HumanoidBoneMapping& TargetMap = TargetAvatar.Bones[BoneIndex];
        if (!SourceMap.IsMapped() || !TargetMap.IsMapped() ||
            std::cmp_greater_equal(TargetMap.JointIndex, TargetJointCount)) {
            continue;
        }
        if (OptionalSourceSkeleton != nullptr &&
            std::cmp_greater_equal(SourceMap.JointIndex, OptionalSourceSkeleton->Joints.size())) {
            continue;
        }

        RetargetJointMap& Destination = Pair.TargetJoints[static_cast<usize>(TargetMap.JointIndex)];
        Destination.IsMapped = true;
        Destination.IsHips = (static_cast<asset::HumanoidBoneId>(BoneIndex) == asset::HumanoidBoneId::Hips);
        Destination.SourceJointIndex = SourceMap.JointIndex;
        Destination.SourceInverseTPoseModelRotation = glm::normalize(glm::inverse(SourceMap.TPoseModelRotation));
        Destination.TargetTPoseModelRotation = glm::normalize(TargetMap.TPoseModelRotation);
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
    OutLocalPoses.resize(TargetJointCount);
    for (usize JIndex = 0; JIndex < TargetJointCount; ++JIndex) {
        const asset::SkeletonJointDescription& Joint = TargetSkeleton.Joints[JIndex];
        OutLocalPoses[JIndex] = JointLocalTransform{
            .Translation = Joint.BindTranslation,
            .Rotation = Joint.BindRotation,
            .Scale = Joint.BindScale,
        };
    }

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
        if (Map.IsMapped && Map.SourceJointIndex >= 0 &&
            std::cmp_less(Map.SourceJointIndex, Scratch.SourceModelMatrices.size())) {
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
                    OptionalRigPair->HipsHeightScale;
                const core::Vec3 DesiredModelPosition = OptionalRigPair->TargetHipsBindModelPosition + ScaledDelta;
                if (!HasParent) {
                    OutLocalPoses[JIndex].Translation = DesiredModelPosition;
                } else {
                    const core::Vec3 InverseParentScale{
                        (std::abs(ParentModelScale.x) > 1e-5f) ? (1.0f / ParentModelScale.x) : 1.0f,
                        (std::abs(ParentModelScale.y) > 1e-5f) ? (1.0f / ParentModelScale.y) : 1.0f,
                        (std::abs(ParentModelScale.z) > 1e-5f) ? (1.0f / ParentModelScale.z) : 1.0f,
                    };
                    OutLocalPoses[JIndex].Translation = TargetJoint.BindTranslation +
                        ((glm::inverse(ParentModelRotation) * ScaledDelta) * InverseParentScale);
                }
            }
        } else {
            Scratch.TargetModelRotations[JIndex] = glm::normalize(ParentModelRotation * OutLocalPoses[JIndex].Rotation);
        }
    }
}

}  // namespace plana::anim
