#include "AnimationEvaluation.h"

namespace plana::anim {

AnimationWorkerScratch& WorkerScratch() noexcept {
    thread_local AnimationWorkerScratch Scratch;
    return Scratch;
}

MmdSolveScratch& MmdWorkerScratch() noexcept {
    thread_local MmdSolveScratch Scratch;
    return Scratch;
}

std::vector<u8>& MmdIkEnabledScratch() noexcept {
    thread_local std::vector<u8> Enabled;
    return Enabled;
}

namespace {

[[nodiscard]] core::Quat ReadQuatAt(std::span<const f32> Values, u32 BaseFloatIndex) noexcept {
    const core::Quat Raw{
        Values[BaseFloatIndex + 3u],
        Values[BaseFloatIndex + 0u],
        Values[BaseFloatIndex + 1u],
        Values[BaseFloatIndex + 2u],
    };
    if (!std::isfinite(Raw.w) || !std::isfinite(Raw.x) || !std::isfinite(Raw.y) || !std::isfinite(Raw.z)) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const f32 LengthSquared = glm::dot(Raw, Raw);
    return (LengthSquared > 1e-8f) ? (Raw / std::sqrt(LengthSquared)) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
}

[[nodiscard]] core::Vec3 ReadVec3At(std::span<const f32> Values, u32 BaseFloatIndex) noexcept {
    const core::Vec3 Raw{
        Values[BaseFloatIndex + 0u],
        Values[BaseFloatIndex + 1u],
        Values[BaseFloatIndex + 2u],
    };
    if (!std::isfinite(Raw.x) || !std::isfinite(Raw.y) || !std::isfinite(Raw.z)) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    return Raw;
}

}  // namespace

void InitializeBindPose(const asset::SkeletonAssetData& Skeleton, std::vector<JointLocalTransform>& OutLocalPoses) {
    OutLocalPoses.resize(Skeleton.Joints.size());
    for (usize JIndex = 0; JIndex < Skeleton.Joints.size(); ++JIndex) {
        const asset::SkeletonJointDescription& Joint = Skeleton.Joints[JIndex];
        OutLocalPoses[JIndex] = JointLocalTransform{
            .Translation = Joint.BindTranslation,
            .Rotation = Joint.BindRotation,
            .Scale = Joint.BindScale,
        };
    }
}

[[nodiscard]] bool DidPhaseCrossThreshold(f32 PreviousPhase, f32 CurrentPhase, f32 TriggerPhase) noexcept {
    if (std::abs(CurrentPhase - PreviousPhase) <= 1e-6f) {
        return false;
    }
    if (CurrentPhase > PreviousPhase) {
        return PreviousPhase < TriggerPhase && TriggerPhase <= CurrentPhase;
    }
    // Wrapped across 1.0 -> 0.0
    return TriggerPhase > PreviousPhase || TriggerPhase <= CurrentPhase;
}

void AccumulateMorphWeight(
    std::vector<ActiveMorphWeightEntry>& List,
    std::string_view MeshPath,
    std::string_view MorphName,
    i32 MorphIndex,
    f32 Weight
) {
    if (!std::isfinite(Weight) || std::abs(Weight) <= 1e-4f) {
        return;
    }
    for (ActiveMorphWeightEntry& Existing : List) {
        const bool SameMesh = Existing.MeshLogicalPath == MeshPath;
        const bool SameTarget = (MorphIndex >= 0 && Existing.MorphTargetIndex == MorphIndex) ||
            (!MorphName.empty() && Existing.MorphTargetName == MorphName);
        if (SameMesh && SameTarget) {
            Existing.Weight = std::clamp(Existing.Weight + Weight, 0.0f, 1.5f);
            return;
        }
    }
    List.push_back(
        ActiveMorphWeightEntry{
            .MeshLogicalPath = std::string(MeshPath),
            .MorphTargetName = std::string(MorphName),
            .MorphTargetIndex = MorphIndex,
            .Weight = std::clamp(Weight, 0.0f, 1.5f),
        }
    );
}

void SampleAnimationClip(
    const asset::SkeletonAssetData& Skeleton,
    const asset::AnimationAssetData& Clip,
    f32 TimeSec,
    bool Looping,
    std::vector<JointLocalTransform>& OutLocalPoses
) {
    InitializeBindPose(Skeleton, OutLocalPoses);
    if (Skeleton.Joints.empty() || Clip.Channels.empty()) {
        return;
    }

    const f32 EvaluationTime = ResolveClipTime(Clip, TimeSec, Looping);

    for (const asset::AnimationChannelBinaryDescription& Ch : Clip.Channels) {
        if (!asset::IsJointPoseProperty(Ch.TargetProperty) || Ch.SampleCount == 0 ||
            Ch.TargetJointIndex >= OutLocalPoses.size()) {
            continue;
        }
        const u32 Stride = (Ch.TargetProperty == asset::AnimationTargetProperty::Rotation) ? 4u : 3u;
        if (static_cast<u64>(Ch.FirstTimeIndex) + Ch.SampleCount > Clip.KeyframeTimes.size() ||
            static_cast<u64>(Ch.FirstValueIndex) + static_cast<u64>(Ch.SampleCount) * Stride >
                Clip.KeyframeValues.size()) {
            continue;
        }

        const std::span<const f32> Times(Clip.KeyframeTimes.data() + Ch.FirstTimeIndex, Ch.SampleCount);

        const auto [Frame0, Frame1, Alpha] = FindClipKeySegment(Times, EvaluationTime, Ch.Interpolation);

        JointLocalTransform& TargetJoint = OutLocalPoses[Ch.TargetJointIndex];
        const u32 ValueBase0 = Ch.FirstValueIndex + Frame0 * Stride;
        const u32 ValueBase1 = Ch.FirstValueIndex + Frame1 * Stride;

        switch (Ch.TargetProperty) {
            case asset::AnimationTargetProperty::Translation: {
                const core::Vec3 V0 = ReadVec3At(Clip.KeyframeValues, ValueBase0);
                const core::Vec3 V1 = ReadVec3At(Clip.KeyframeValues, ValueBase1);
                TargetJoint.Translation = glm::mix(V0, V1, Alpha);
                break;
            }
            case asset::AnimationTargetProperty::Rotation: {
                const core::Quat Q0 = ReadQuatAt(Clip.KeyframeValues, ValueBase0);
                const core::Quat Q1 = ReadQuatAt(Clip.KeyframeValues, ValueBase1);
                TargetJoint.Rotation = core::SlerpShortest(Q0, Q1, Alpha);
                break;
            }
            case asset::AnimationTargetProperty::Scale: {
                const core::Vec3 S0 = ReadVec3At(Clip.KeyframeValues, ValueBase0);
                const core::Vec3 S1 = ReadVec3At(Clip.KeyframeValues, ValueBase1);
                TargetJoint.Scale = glm::mix(S0, S1, Alpha);
                break;
            }
            case asset::AnimationTargetProperty::MorphWeights:
            case asset::AnimationTargetProperty::CameraOrbit:
            case asset::AnimationTargetProperty::EntityField:
            case asset::AnimationTargetProperty::IkEnabled:
                break;
        }
    }
}

void BlendLocalPoses(
    std::span<const JointLocalTransform> PoseA,
    std::span<const JointLocalTransform> PoseB,
    f32 Alpha,
    std::vector<JointLocalTransform>& OutBlended
) {
    const usize Count = std::min(PoseA.size(), PoseB.size());
    OutBlended.resize(Count);
    const f32 T = std::clamp(Alpha, 0.0f, 1.0f);
    for (usize Index = 0; Index < Count; ++Index) {
        OutBlended[Index].Translation = glm::mix(PoseA[Index].Translation, PoseB[Index].Translation, T);
        OutBlended[Index].Rotation = core::SlerpShortest(PoseA[Index].Rotation, PoseB[Index].Rotation, T);
        OutBlended[Index].Scale = glm::mix(PoseA[Index].Scale, PoseB[Index].Scale, T);
    }
}

void SampleResolvedClip(
    const asset::SkeletonAssetData& TargetSkeleton,
    const ResolvedClipRef& Ref,
    f32 TimeSec,
    bool Looping,
    std::vector<JointLocalTransform>& OutPose,
    AnimationWorkerScratch& Scratch,
    std::vector<ActiveMorphWeightEntry>* OptionalOutMorphs
) {
    if (!Ref.Clip) {
        InitializeBindPose(TargetSkeleton, OutPose);
        if (OptionalOutMorphs != nullptr) {
            OptionalOutMorphs->clear();
        }
        return;
    }
    SampleClipRetargeted(
        TargetSkeleton,
        *Ref.Clip,
        Ref.SourceSkeleton.get(),
        Ref.RigPair.get(),
        TimeSec,
        Looping,
        OutPose,
        Scratch,
        OptionalOutMorphs
    );
}

core::Vec3 ExtractHipsTranslationFromPose(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsJointIndex,
    std::span<const JointLocalTransform> Pose
) {
    const usize Count = std::min(Skeleton.Joints.size(), Pose.size());
    if (Count == 0u) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    const usize TargetIndex = (HipsJointIndex >= 0 && std::cmp_less(HipsJointIndex, Count))
        ? static_cast<usize>(HipsJointIndex)
        : (Skeleton.RootJointIndex < Count ? Skeleton.RootJointIndex : 0u);
    core::Vec3 Position = Pose[TargetIndex].Translation;
    i32 ParentIndex = Skeleton.Joints[TargetIndex].ParentIndex;
    usize GuardHops = 0u;
    while (ParentIndex >= 0 && std::cmp_less(ParentIndex, Count) && GuardHops < Count) {
        const JointLocalTransform& Parent = Pose[static_cast<usize>(ParentIndex)];
        Position = Parent.Translation + (Parent.Rotation * (Parent.Scale * Position));
        ParentIndex = Skeleton.Joints[static_cast<usize>(ParentIndex)].ParentIndex;
        ++GuardHops;
    }
    return Position;
}

void EvaluateJointParentChain(
    const asset::SkeletonAssetData& Skeleton,
    usize TargetIndex,
    std::span<const JointLocalTransform> Pose,
    core::Quat& OutParentModelRotation,
    core::Vec3& OutParentModelScale
) noexcept {
    OutParentModelRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    OutParentModelScale = core::Vec3{1.0f, 1.0f, 1.0f};
    const usize Count = std::min(Skeleton.Joints.size(), Pose.size());
    if (TargetIndex >= Count) {
        return;
    }
    i32 ParentIndex = Skeleton.Joints[TargetIndex].ParentIndex;
    usize GuardHops = 0u;
    while (ParentIndex >= 0 && std::cmp_less(ParentIndex, Count) && GuardHops < Count) {
        const JointLocalTransform& Parent = Pose[static_cast<usize>(ParentIndex)];
        OutParentModelRotation = glm::normalize(Parent.Rotation * OutParentModelRotation);
        OutParentModelScale = Parent.Scale * OutParentModelScale;
        ParentIndex = Skeleton.Joints[static_cast<usize>(ParentIndex)].ParentIndex;
        ++GuardHops;
    }
}

core::Vec3 ModelDeltaToJointLocalDelta(
    const asset::SkeletonAssetData& Skeleton,
    usize TargetIndex,
    std::span<const JointLocalTransform> Pose,
    const core::Vec3& ModelDelta
) noexcept {
    core::Quat ParentRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 ParentScale{1.0f, 1.0f, 1.0f};
    EvaluateJointParentChain(Skeleton, TargetIndex, Pose, ParentRotation, ParentScale);
    const core::Vec3 InverseScale{
        (std::abs(ParentScale.x) > 1e-5f) ? (1.0f / ParentScale.x) : 1.0f,
        (std::abs(ParentScale.y) > 1e-5f) ? (1.0f / ParentScale.y) : 1.0f,
        (std::abs(ParentScale.z) > 1e-5f) ? (1.0f / ParentScale.z) : 1.0f,
    };
    return (glm::inverse(ParentRotation) * ModelDelta) * InverseScale;
}

core::Vec3 ExtractHipsBindModelPosition(const asset::SkeletonAssetData& Skeleton, usize TargetIndex) noexcept {
    if (Skeleton.Joints.empty() || TargetIndex >= Skeleton.Joints.size()) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    core::Vec3 Position = Skeleton.Joints[TargetIndex].BindTranslation;
    i32 ParentIndex = Skeleton.Joints[TargetIndex].ParentIndex;
    usize GuardHops = 0u;
    while (ParentIndex >= 0 && std::cmp_less(ParentIndex, Skeleton.Joints.size()) &&
           GuardHops < Skeleton.Joints.size()) {
        const asset::SkeletonJointDescription& Parent = Skeleton.Joints[static_cast<usize>(ParentIndex)];
        Position = Parent.BindTranslation + (Parent.BindRotation * (Parent.BindScale * Position));
        ParentIndex = Parent.ParentIndex;
        ++GuardHops;
    }
    return Position;
}

f32 WrapAnglePi(f32 AngleRad) noexcept {
    while (AngleRad > glm::pi<f32>()) {
        AngleRad -= glm::two_pi<f32>();
    }
    while (AngleRad < -glm::pi<f32>()) {
        AngleRad += glm::two_pi<f32>();
    }
    return AngleRad;
}

// Extracts pitch-invariant horizontal yaw (rad) of Hips in canonical character space using the
// lateral (+X) axis so full 360-degree forward/backward somersaults never trigger 180-deg yaw flips.
f32 ExtractHipsYawFromPose(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsJointIndex,
    const core::Quat& HipsTPoseModelRotation,
    std::span<const JointLocalTransform> Pose
) noexcept {
    const usize Count = std::min(Skeleton.Joints.size(), Pose.size());
    if (Count == 0u) {
        return 0.0f;
    }
    const usize TargetIndex = (HipsJointIndex >= 0 && std::cmp_less(HipsJointIndex, Count))
        ? static_cast<usize>(HipsJointIndex)
        : (Skeleton.RootJointIndex < Count ? Skeleton.RootJointIndex : 0u);
    core::Quat ParentRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 UnusedScale{1.0f, 1.0f, 1.0f};
    EvaluateJointParentChain(Skeleton, TargetIndex, Pose, ParentRotation, UnusedScale);
    const core::Quat HipsModelRotation = glm::normalize(ParentRotation * Pose[TargetIndex].Rotation);
    const core::Quat CanonicalRotation = glm::normalize(HipsModelRotation * glm::inverse(HipsTPoseModelRotation));
    const core::Vec3 CanonicalLeft = CanonicalRotation * core::Vec3{1.0f, 0.0f, 0.0f};
    const f32 HorizontalSquared = CanonicalLeft.x * CanonicalLeft.x + CanonicalLeft.z * CanonicalLeft.z;
    if (HorizontalSquared <= 1e-6f) {
        return 0.0f;
    }
    return std::atan2(-CanonicalLeft.z, CanonicalLeft.x);
}

}  // namespace plana::anim
