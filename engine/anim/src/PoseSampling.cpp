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
    return core::NormalizeOrIdentity(Raw);
}

[[nodiscard]] core::Vec3 ReadVec3At(std::span<const f32> Values, u32 BaseFloatIndex) noexcept {
    return core::Vec3{Values[BaseFloatIndex + 0u], Values[BaseFloatIndex + 1u], Values[BaseFloatIndex + 2u]};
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
    return TriggerPhase > PreviousPhase || TriggerPhase <= CurrentPhase;
}

void AccumulateMorphWeight(
    std::vector<ActiveMorphWeightEntry>& List,
    std::string_view MeshPath,
    std::string_view MorphName,
    i32 MorphIndex,
    f32 Weight
) {
    if (std::abs(Weight) <= 1e-4f) {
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

namespace {

constexpr f32 MinCurveKeySpacingSec = 1.0f / 45.0f;
constexpr f32 MaxCurveKeySpacingSec = 1.0f / 20.0f;

// The keys around a time: it lies between From and To, Alpha of the way.
struct ChannelKeys {
    u32 Before = 0;
    u32 From = 0;
    u32 To = 0;
    u32 After = 0;
    // How long the spans before and after this one are, in lengths of this one.
    f32 SpanBefore = 1.0f;
    f32 SpanAfter = 1.0f;
    f32 Alpha = 0.0f;
    bool Curved = false;
};

// A key without a neighbour, or with one at its own time (a cut), counts as its own neighbour one span away.
[[nodiscard]] ChannelKeys FindChannelKeys(
    std::span<const f32> Times,
    f32 TimeSec,
    asset::AnimationInterpolation Interpolation
) {
    const auto [From, To, Alpha] = FindClipKeySegment(Times, TimeSec, Interpolation);
    const f32 SpanSec = Times[To] - Times[From];
    ChannelKeys Keys{
        .Before = From,
        .From = From,
        .To = To,
        .After = To,
        .Alpha = Alpha,
        .Curved = Interpolation == asset::AnimationInterpolation::Linear && To > From &&
            SpanSec > MinCurveKeySpacingSec && SpanSec <= MaxCurveKeySpacingSec,
    };
    if (Keys.Curved && From > 0u && Times[From] > Times[From - 1u]) {
        Keys.Before = From - 1u;
        Keys.SpanBefore = (Times[From] - Times[From - 1u]) / SpanSec;
    }
    if (Keys.Curved && To + 1u < Times.size() && Times[To + 1u] > Times[To]) {
        Keys.After = To + 1u;
        Keys.SpanAfter = (Times[To + 1u] - Times[To]) / SpanSec;
    }
    return Keys;
}

// Catmull-Rom through four keys, each at its own time: between two far neighbours a short span stays nearly straight.
template <typename VectorType>
[[nodiscard]] VectorType CurveThrough(
    const ChannelKeys& Keys,
    const VectorType& Before,
    const VectorType& From,
    const VectorType& To,
    const VectorType& After
) {
    const VectorType Step = To - From;
    const VectorType LeaveFrom =
        ((From - Before) / Keys.SpanBefore + Step * Keys.SpanBefore) / (Keys.SpanBefore + 1.0f);
    const VectorType ReachTo = (Step * Keys.SpanAfter + (After - To) / Keys.SpanAfter) / (1.0f + Keys.SpanAfter);
    const f32 T = Keys.Alpha;
    const f32 T2 = T * T;
    const f32 T3 = T2 * T;
    return From + LeaveFrom * (T3 - 2.0f * T2 + T) + Step * (3.0f * T2 - 2.0f * T3) + ReachTo * (T3 - T2);
}

template <typename ReadKeyFunction>
[[nodiscard]] core::Vec3 CurveBetweenPoints(const ChannelKeys& Keys, const ReadKeyFunction& ReadKey) {
    return CurveThrough(Keys, ReadKey(Keys.Before), ReadKey(Keys.From), ReadKey(Keys.To), ReadKey(Keys.After));
}

template <typename ReadKeyFunction>
[[nodiscard]] core::Quat CurveBetweenRotations(const ChannelKeys& Keys, const ReadKeyFunction& ReadKey) {
    const auto NextTo = [&](u32 Key, const core::Vec4& Neighbour) {
        const core::Quat Rotation = ReadKey(Key);
        const core::Vec4 Value{Rotation.x, Rotation.y, Rotation.z, Rotation.w};
        return glm::dot(Value, Neighbour) < 0.0f ? -Value : Value;
    };
    const core::Vec4 From = NextTo(Keys.From, core::Vec4{0.0f});
    const core::Vec4 To = NextTo(Keys.To, From);
    const core::Vec4 Shown = CurveThrough(Keys, NextTo(Keys.Before, From), From, To, NextTo(Keys.After, To));
    return core::NormalizeOrIdentity(core::Quat{Shown.w, Shown.x, Shown.y, Shown.z});
}

}  // namespace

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
        if (!asset::IsJointPoseProperty(Ch.TargetProperty) || Ch.TargetJointIndex >= OutLocalPoses.size()) {
            continue;
        }
        const u32 Stride = (Ch.TargetProperty == asset::AnimationTargetProperty::Rotation) ? 4u : 3u;
        const std::optional<std::span<const f32>> ChannelTimes = FindChannelTimes(Clip, Ch, Stride);
        if (!ChannelTimes) {
            continue;
        }
        const ChannelKeys Keys = FindChannelKeys(*ChannelTimes, EvaluationTime, Ch.Interpolation);
        const auto Vec3Key = [&](u32 Key) {
            return ReadVec3At(Clip.KeyframeValues, Ch.FirstValueIndex + Key * 3u);
        };
        const auto QuatKey = [&](u32 Key) {
            return ReadQuatAt(Clip.KeyframeValues, Ch.FirstValueIndex + Key * 4u);
        };

        JointLocalTransform& TargetJoint = OutLocalPoses[Ch.TargetJointIndex];
        switch (Ch.TargetProperty) {
            case asset::AnimationTargetProperty::Translation:
                TargetJoint.Translation = Keys.Curved ? CurveBetweenPoints(Keys, Vec3Key)
                                                      : glm::mix(Vec3Key(Keys.From), Vec3Key(Keys.To), Keys.Alpha);
                break;
            case asset::AnimationTargetProperty::Rotation:
                TargetJoint.Rotation = Keys.Curved
                    ? CurveBetweenRotations(Keys, QuatKey)
                    : core::SlerpShortest(QuatKey(Keys.From), QuatKey(Keys.To), Keys.Alpha);
                break;
            case asset::AnimationTargetProperty::Scale:
                TargetJoint.Scale = glm::mix(Vec3Key(Keys.From), Vec3Key(Keys.To), Keys.Alpha);
                break;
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
    const usize TargetIndex = (IsValidJointIndex(HipsJointIndex, Count))
        ? static_cast<usize>(HipsJointIndex)
        : (Skeleton.RootJointIndex < Count ? Skeleton.RootJointIndex : 0u);
    core::Vec3 Position = Pose[TargetIndex].Translation;
    i32 ParentIndex = Skeleton.Joints[TargetIndex].ParentIndex;
    while (IsValidJointIndex(ParentIndex, Count)) {
        const JointLocalTransform& Parent = Pose[static_cast<usize>(ParentIndex)];
        Position = Parent.Translation + (Parent.Rotation * (Parent.Scale * Position));
        ParentIndex = Skeleton.Joints[static_cast<usize>(ParentIndex)].ParentIndex;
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
    while (IsValidJointIndex(ParentIndex, Count)) {
        const JointLocalTransform& Parent = Pose[static_cast<usize>(ParentIndex)];
        OutParentModelRotation = glm::normalize(Parent.Rotation * OutParentModelRotation);
        OutParentModelScale = Parent.Scale * OutParentModelScale;
        ParentIndex = Skeleton.Joints[static_cast<usize>(ParentIndex)].ParentIndex;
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
    return (glm::inverse(ParentRotation) * ModelDelta) * SafeInverseScale(ParentScale);
}

core::Vec3 BindModelPosition(const asset::SkeletonAssetData& Skeleton, usize TargetIndex) noexcept {
    if (Skeleton.Joints.empty() || TargetIndex >= Skeleton.Joints.size()) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    core::Vec3 Position = Skeleton.Joints[TargetIndex].BindTranslation;
    i32 ParentIndex = Skeleton.Joints[TargetIndex].ParentIndex;
    while (IsValidJointIndex(ParentIndex, Skeleton.Joints.size())) {
        const asset::SkeletonJointDescription& Parent = Skeleton.Joints[static_cast<usize>(ParentIndex)];
        Position = Parent.BindTranslation + (Parent.BindRotation * (Parent.BindScale * Position));
        ParentIndex = Parent.ParentIndex;
    }
    return Position;
}

std::optional<f32> MeasureLegLength(const asset::SkeletonAssetData& Skeleton, i32 Thigh, i32 Calf, i32 Foot) noexcept {
    const usize Count = Skeleton.Joints.size();
    if (!IsValidJointIndex(Thigh, Count) || !IsValidJointIndex(Calf, Count) || !IsValidJointIndex(Foot, Count)) {
        return std::nullopt;
    }
    const core::Vec3 Knee = BindModelPosition(Skeleton, static_cast<usize>(Calf));
    return glm::distance(BindModelPosition(Skeleton, static_cast<usize>(Thigh)), Knee) +
        glm::distance(Knee, BindModelPosition(Skeleton, static_cast<usize>(Foot)));
}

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
    const usize TargetIndex = (IsValidJointIndex(HipsJointIndex, Count))
        ? static_cast<usize>(HipsJointIndex)
        : (Skeleton.RootJointIndex < Count ? Skeleton.RootJointIndex : 0u);
    core::Quat ParentRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 UnusedScale{1.0f, 1.0f, 1.0f};
    EvaluateJointParentChain(Skeleton, TargetIndex, Pose, ParentRotation, UnusedScale);
    const core::Quat HipsModelRotation = glm::normalize(ParentRotation * Pose[TargetIndex].Rotation);
    const core::Quat CanonicalRotation = glm::normalize(HipsModelRotation * glm::inverse(HipsTPoseModelRotation));
    const core::Vec3 CanonicalRight = CanonicalRotation * core::Axis::Right;
    const f32 HorizontalSquared = CanonicalRight.x * CanonicalRight.x + CanonicalRight.z * CanonicalRight.z;
    if (HorizontalSquared <= 1e-6f) {
        return 0.0f;
    }
    return std::atan2(-CanonicalRight.z, CanonicalRight.x);
}

}  // namespace plana::anim
