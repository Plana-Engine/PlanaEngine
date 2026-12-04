#include "plana/anim/HumanoidRetargeter.h"

#include <algorithm>
#include <cmath>
#include <span>

#include "plana/anim/AnimationSystem.h"
#include "plana/anim/ClipChannels.h"

namespace plana::anim {

namespace {

void ComputeModelMatricesScratch(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const JointLocalTransform> LocalPoses,
    std::vector<core::Mat4>& OutModelMatrices,
    std::vector<u8>& ScratchVisit
) {
    const usize JointCount = Skeleton.Joints.size();
    OutModelMatrices.resize(JointCount, core::Mat4{1.0f});
    if (JointCount == 0 || LocalPoses.size() < JointCount) {
        return;
    }
    ScratchVisit.assign(JointCount, 0u);
    auto EvalJoint = [&](auto&& Self, usize Idx) -> void {
        if (ScratchVisit[Idx] == 2u) {
            return;
        }
        if (ScratchVisit[Idx] == 1u) {
            OutModelMatrices[Idx] = LocalPoses[Idx].ToMatrix();
            ScratchVisit[Idx] = 2u;
            return;
        }
        ScratchVisit[Idx] = 1u;
        const i32 ParentIdx = Skeleton.Joints[Idx].ParentIndex;
        const core::Mat4 LocalMatrix = LocalPoses[Idx].ToMatrix();
        if (ParentIdx >= 0 && std::cmp_less(ParentIdx, JointCount)) {
            Self(Self, static_cast<usize>(ParentIdx));
            OutModelMatrices[Idx] = OutModelMatrices[static_cast<usize>(ParentIdx)] * LocalMatrix;
        } else {
            OutModelMatrices[Idx] = LocalMatrix;
        }
        ScratchVisit[Idx] = 2u;
    };
    for (usize Idx = 0; Idx < JointCount; ++Idx) {
        EvalJoint(EvalJoint, Idx);
    }
}

void SampleMorphWeightChannels(
    const asset::AnimationAssetData& Clip,
    f32 TimeSeconds,
    bool Looping,
    std::vector<ActiveMorphWeightEntry>& OutMorphWeights
) {
    OutMorphWeights.clear();
    if (Clip.Channels.empty()) {
        return;
    }

    const f32 EvalTime = ResolveClipTime(Clip, TimeSeconds, Looping);

    for (const asset::AnimationChannelBinaryDesc& Ch : Clip.Channels) {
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
        const auto [Frame0, Frame1, Alpha] = FindClipKeySegment(Times, EvalTime, Ch.Interpolation);

        std::string MeshPath;
        if ((Ch.ChannelFlags & asset::AnimationChannelFlags::HasTargetName) != 0 &&
            Ch.TargetNameIndex < Clip.ChannelTargetNames.size()) {
            MeshPath = Clip.ChannelTargetNames[Ch.TargetNameIndex];
        }

        const u32 Base0 = Ch.FirstValueIndex + Frame0 * Arity;
        const u32 Base1 = Ch.FirstValueIndex + Frame1 * Arity;
        for (u32 MIdx = 0; MIdx < Arity; ++MIdx) {
            const f32 W0 = Clip.KeyframeValues[Base0 + MIdx];
            const f32 W1 = Clip.KeyframeValues[Base1 + MIdx];
            const f32 Weight = glm::mix(W0, W1, Alpha);
            if (std::isfinite(Weight) && std::abs(Weight) > 1e-4f) {
                OutMorphWeights.push_back(
                    ActiveMorphWeightEntry{
                        .MeshLogicalPath = MeshPath,
                        .MorphTargetName = {},
                        .MorphTargetIndex = static_cast<i32>(MIdx),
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
    const f32 SafeSrcHips = std::max(0.15f, SourceAvatar.ReferenceHipsHeightM);
    const f32 SafeTgtHips = std::max(0.15f, TargetAvatar.ReferenceHipsHeightM);
    Pair.HipsHeightScale = std::clamp(SafeTgtHips / SafeSrcHips, 0.2f, 5.0f);

    std::vector<core::Mat4> TargetBindMats;
    asset::ComputeSkeletonBindModelMatrices(TargetSkeleton, TargetBindMats);
    if (const i32 TgtHips = TargetAvatar.FindJointIndex(asset::HumanoidBoneId::Hips);
        TgtHips >= 0 && std::cmp_less(TgtHips, TargetBindMats.size())) {
        Pair.TargetHipsBindModelPos = core::Vec3{TargetBindMats[static_cast<usize>(TgtHips)][3]};
    } else {
        Pair.TargetHipsBindModelPos = core::Vec3{0.0f, SafeTgtHips, 0.0f};
    }

    if (OptionalSourceSkeleton != nullptr) {
        std::vector<core::Mat4> SrcBindMats;
        asset::ComputeSkeletonBindModelMatrices(*OptionalSourceSkeleton, SrcBindMats);
        if (const i32 SrcHips = SourceAvatar.FindJointIndex(asset::HumanoidBoneId::Hips);
            SrcHips >= 0 && std::cmp_less(SrcHips, SrcBindMats.size())) {
            Pair.SourceHipsBindModelPos = core::Vec3{SrcBindMats[static_cast<usize>(SrcHips)][3]};
        } else {
            Pair.SourceHipsBindModelPos = core::Vec3{0.0f, SafeSrcHips, 0.0f};
        }
    } else {
        Pair.SourceHipsBindModelPos = core::Vec3{0.0f, SafeSrcHips, 0.0f};
    }

    // Build topological parent-before-child evaluation order over TargetSkeleton.
    Pair.TargetEvalOrder.reserve(TargetJointCount);
    std::vector<u8> Emitted(TargetJointCount, 0u);
    auto EmitTopological = [&](auto&& Self, usize JIdx) -> void {
        if (JIdx >= TargetJointCount || Emitted[JIdx] != 0u) {
            return;
        }
        Emitted[JIdx] = 1u;
        const i32 PIdx = TargetSkeleton.Joints[JIdx].ParentIndex;
        if (PIdx >= 0 && std::cmp_less(PIdx, TargetJointCount)) {
            Self(Self, static_cast<usize>(PIdx));
        }
        Pair.TargetEvalOrder.push_back(static_cast<u32>(JIdx));
    };
    for (usize JIdx = 0; JIdx < TargetJointCount; ++JIdx) {
        EmitTopological(EmitTopological, JIdx);
    }

    for (usize BoneIdx = 0; BoneIdx < asset::HumanoidBoneCount; ++BoneIdx) {
        const asset::HumanoidBoneMapping& SrcMap = SourceAvatar.Bones[BoneIdx];
        const asset::HumanoidBoneMapping& TgtMap = TargetAvatar.Bones[BoneIdx];
        if (!SrcMap.IsMapped() || !TgtMap.IsMapped() || std::cmp_greater_equal(TgtMap.JointIndex, TargetJointCount)) {
            continue;
        }
        if (OptionalSourceSkeleton != nullptr &&
            std::cmp_greater_equal(SrcMap.JointIndex, OptionalSourceSkeleton->Joints.size())) {
            continue;
        }

        RetargetJointMap& Dst = Pair.TargetJoints[static_cast<usize>(TgtMap.JointIndex)];
        Dst.IsMapped = true;
        Dst.IsHips = (static_cast<asset::HumanoidBoneId>(BoneIdx) == asset::HumanoidBoneId::Hips);
        Dst.SourceJointIndex = SrcMap.JointIndex;
        Dst.SourceInvTPoseModelRot = glm::normalize(glm::inverse(SrcMap.TPoseModelRotation));
        Dst.TargetTPoseModelRot = glm::normalize(TgtMap.TPoseModelRotation);
    }

    return Pair;
}

void SampleClipRetargeted(
    const asset::SkeletonAssetData& TargetSkeleton,
    const asset::AnimationAssetData& Clip,
    const asset::SkeletonAssetData* OptionalSourceSkeleton,
    const RetargetRigPair* OptionalRigPair,
    f32 TimeSeconds,
    bool Looping,
    std::vector<JointLocalTransform>& OutLocalPoses,
    AnimWorkerScratch& Scratch,
    std::vector<ActiveMorphWeightEntry>* OptionalOutMorphWeights
) {
    if (OptionalOutMorphWeights != nullptr) {
        SampleMorphWeightChannels(Clip, TimeSeconds, Looping, *OptionalOutMorphWeights);
    }

    if (OptionalRigPair == nullptr || OptionalRigPair->IsIdentityPassThrough || OptionalSourceSkeleton == nullptr) {
        SampleAnimationClip(TargetSkeleton, Clip, TimeSeconds, Looping, OutLocalPoses);
        return;
    }

    // 1. Sample clip onto its authoring SourceSkeleton and evaluate source model-space FK.
    SampleAnimationClip(*OptionalSourceSkeleton, Clip, TimeSeconds, Looping, Scratch.SourceLocalPose);
    ComputeModelMatricesScratch(
        *OptionalSourceSkeleton,
        Scratch.SourceLocalPose,
        Scratch.SourceModelMatrices,
        Scratch.VisitState
    );

    // 2. Initialize TargetSkeleton to its bind pose and transfer model-space deltas from T-Pose.
    const usize TargetJointCount = TargetSkeleton.Joints.size();
    OutLocalPoses.resize(TargetJointCount);
    for (usize JIdx = 0; JIdx < TargetJointCount; ++JIdx) {
        const asset::SkeletonJointDesc& Joint = TargetSkeleton.Joints[JIdx];
        OutLocalPoses[JIdx] = JointLocalTransform{
            .Translation = Joint.BindTranslation,
            .Rotation = Joint.BindRotation,
            .Scale = Joint.BindScale,
        };
    }

    Scratch.TargetModelRotations.assign(TargetJointCount, core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    Scratch.TargetModelScales.assign(TargetJointCount, core::Vec3{1.0f, 1.0f, 1.0f});

    for (const u32 JIdx : OptionalRigPair->TargetEvalOrder) {
        const asset::SkeletonJointDesc& TgtJoint = TargetSkeleton.Joints[JIdx];
        const bool HasParent = TgtJoint.ParentIndex >= 0 && std::cmp_less(TgtJoint.ParentIndex, TargetJointCount);
        const core::Quat ParentModelRot = HasParent
            ? Scratch.TargetModelRotations[static_cast<usize>(TgtJoint.ParentIndex)]
            : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        const core::Vec3 ParentModelScale = HasParent
            ? Scratch.TargetModelScales[static_cast<usize>(TgtJoint.ParentIndex)]
            : core::Vec3{1.0f, 1.0f, 1.0f};
        Scratch.TargetModelScales[JIdx] = ParentModelScale * OutLocalPoses[JIdx].Scale;

        const RetargetJointMap& Map = OptionalRigPair->TargetJoints[JIdx];
        if (Map.IsMapped && Map.SourceJointIndex >= 0 &&
            std::cmp_less(Map.SourceJointIndex, Scratch.SourceModelMatrices.size())) {
            const auto SrcU = static_cast<usize>(Map.SourceJointIndex);
            const core::Quat SrcAnimModelRot = core::ExtractRotation(Scratch.SourceModelMatrices[SrcU]);
            const core::Quat DeltaFromTPose = glm::normalize(SrcAnimModelRot * Map.SourceInvTPoseModelRot);
            const core::Quat TgtAnimModelRot = glm::normalize(DeltaFromTPose * Map.TargetTPoseModelRot);

            OutLocalPoses[JIdx].Rotation = glm::normalize(glm::inverse(ParentModelRot) * TgtAnimModelRot);
            Scratch.TargetModelRotations[JIdx] = TgtAnimModelRot;

            if (Map.IsHips) {
                const core::Vec3 SrcHipsPos{Scratch.SourceModelMatrices[SrcU][3]};
                const core::Vec3 ScaledDelta =
                    (SrcHipsPos - OptionalRigPair->SourceHipsBindModelPos) * OptionalRigPair->HipsHeightScale;
                const core::Vec3 DesiredModelPos = OptionalRigPair->TargetHipsBindModelPos + ScaledDelta;
                if (!HasParent) {
                    OutLocalPoses[JIdx].Translation = DesiredModelPos;
                } else {
                    const core::Vec3 InvParentScale{
                        (std::abs(ParentModelScale.x) > 1e-5f) ? (1.0f / ParentModelScale.x) : 1.0f,
                        (std::abs(ParentModelScale.y) > 1e-5f) ? (1.0f / ParentModelScale.y) : 1.0f,
                        (std::abs(ParentModelScale.z) > 1e-5f) ? (1.0f / ParentModelScale.z) : 1.0f,
                    };
                    OutLocalPoses[JIdx].Translation =
                        TgtJoint.BindTranslation + ((glm::inverse(ParentModelRot) * ScaledDelta) * InvParentScale);
                }
            }
        } else {
            Scratch.TargetModelRotations[JIdx] = glm::normalize(ParentModelRot * OutLocalPoses[JIdx].Rotation);
        }
    }
}

}  // namespace plana::anim
