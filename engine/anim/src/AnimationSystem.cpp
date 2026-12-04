#include "plana/anim/AnimationSystem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>
#include <utility>

#include "plana/anim/ClipChannels.h"
#include "plana/anim/LocomotionAdjustment.h"
#include "plana/anim/MmdRigSolver.h"
#include "plana/anim/MotionMatching.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/Timer.h"

namespace plana::anim {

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

struct ResolvedClipRef {
    asset::AnimationAssetPtr Clip;
    asset::SkeletonAssetPtr SourceSkeleton;
    RetargetRigPairPtr RigPair;
};

struct ClipLeaseSlot {
    std::string Path;
    asset::AnimationLease Lease;
    std::string CachedSourceAvatarPath;
    asset::HumanoidAvatarPtr CachedSourceAvatar;
    std::string SourceSkeletonPath;
    asset::SkeletonLease SourceSkeletonLease;
    core::Uuid CachedSourceSkeletonHash{};
    core::Uuid CachedTargetSkeletonHash{};
    const asset::HumanoidAvatarData* CachedTargetAvatarPtr = nullptr;
    RetargetRigPairPtr CachedRigPair;
};

struct RetargetPairKey {
    core::Uuid SourceSkeletonHash{};
    core::Uuid TargetSkeletonHash{};

    constexpr bool operator==(const RetargetPairKey&) const noexcept = default;
};

struct RetargetPairKeyHasher {
    [[nodiscard]] constexpr usize operator()(const RetargetPairKey& Key) const noexcept {
        const core::UuidHasher Hasher{};
        const usize H1 = Hasher(Key.SourceSkeletonHash);
        const usize H2 = Hasher(Key.TargetSkeletonHash);
        return H1 ^ (H2 + 0x9E3779B97F4A7C15ULL + (H1 << 6u) + (H1 >> 2u));
    }
};

bool DidPhaseCrossThreshold(f32 PreviousPhase, f32 CurrentPhase, f32 TriggerPhase) noexcept {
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
            default:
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
};

// Per-entity rebuildable caches of AnimationSystem (asset leases, joint indices, skinning matrices, SpringBone rig,
// last-evaluation telemetry). Everything the next evaluation reads back lives in the entity's
// AnimationRuntimeComponent, so dropping this table (ResetState) never changes the animation result.
struct EntityAnimationRuntimeState {
    // This tick's evaluation copy of the Animator while an external clock drives it (AnimatorComponent
    // ExternalDrive*): rebuilt from the component every tick, so evaluation never writes the authored fields.
    AnimatorComponent DrivenAnimator;

    // Skinning matrices of the last evaluation for the renderer (model-space matrices and local poses are carried
    // state in AnimationRuntimeComponent).
    std::vector<core::Mat4> SkinningMatrices;
    std::string LastActiveClipPath;

    // Cached clip-start (t = 0) Hips yaw for the active Root Motion clip, so the per-tick yaw lock and
    // translation re-basing never re-sample the clip start pose. Keyed by weak ownership (immune to a
    // reloaded asset reusing a freed address) and invalidated whenever the Hips joint / T-pose is re-resolved.
    std::weak_ptr<const asset::AnimationAssetData> RootYawBaseClip;
    std::weak_ptr<const RetargetRigPair> RootYawBaseRigPair;
    bool RootYawBaseValid = false;
    f32 RootYawBaseRad = 0.0f;

    CachedHumanoidJoints Joints{};
    std::string CachedSkeletonPath;
    std::string CachedAvatarPath;
    asset::SkeletonLease SkeletonLease;
    asset::HumanoidAvatarPtr Avatar;

    world::EntityId MasterPoseEntity{};
    std::array<ClipLeaseSlot, 6> FixedClipLeases{};
    std::unordered_map<std::string, ClipLeaseSlot> GraphClipLeases;

    std::vector<f32> LastBlendWeights2D;
    std::vector<std::string> LastBlendClips2D;
    // Searchable frames of the motion matching database in use (0 = off or still loading).
    u32 MotionDatabaseFrames = 0;

    std::vector<ActiveMorphWeightEntry> ActiveMorphWeights;
    std::vector<ActiveMorphWeightEntry> PreviousMorphWeights;
    std::vector<AnimationNotifyEvent> LocalNotifies;

    // SpringBone rig (rebuilt when avatar / skeleton / budget change); the Verlet state is in
    // AnimationRuntimeComponent.
    SpringBoneRig SpringRig;
    asset::HumanoidAvatarPtr SpringRigAvatar;
    asset::SkeletonAssetPtr SpringRigSkeleton;
    u32 SpringRigMaxJoints = 0;

    // Last MMD rig evaluation (append bones + IK) of a PMX-converted skeleton.
    MmdSolveStats MmdStats{};
};

namespace {

struct EvaluateSampleInput {
    ResolvedClipRef Ref;
    core::Vec2 VelocityLocal{0.0f, 0.0f};
    f32 PlaybackScale = 1.0f;
};

struct EvaluationWorkItem {
    world::EntityId Entity{};
    f32 EffectiveDeltaSec = 0.0f;
    SkeletalMeshComponent* SkeletonMesh = nullptr;
    AnimatorComponent* Animator = nullptr;
    FootPlacementComponent* FootComponent = nullptr;
    const FootLockComponent* FootLock = nullptr;
    const LocomotionLeanComponent* Lean = nullptr;
    const StrideWarpingComponent* StrideWarping = nullptr;
    const LandingAbsorptionComponent* Landing = nullptr;
    const CrouchPoseComponent* Crouch = nullptr;
    // Planar speed the blended locomotion clips represent this tick (0 = not a locomotion pose).
    f32 ClipSpeedMps = 0.0f;
    core::Vec2 ClipDirection{0.0f, 0.0f};  // where the sampled steps go, character-local; 0 = along the travel
    LookAtIkComponent* LookAtComponent = nullptr;
    HandIkComponent* HandComponent = nullptr;
    ExpressionComponent* Expression = nullptr;
    // An external clock drives the clip this tick: auto blink pauses (the clip's morph keys own the face).
    bool ExternalDrive = false;
    core::WorldPosition64 EntityWorldPosition{0.0, 0.0, 0.0};
    core::Quat EntityWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 EntityWorldScale{1.0f, 1.0f, 1.0f};

    EntityAnimationRuntimeState* State = nullptr;
    // Valid only during Step(): no structural change touches the AnimationRuntime pool while workers run.
    AnimationRuntimeComponent* Carried = nullptr;
    asset::SkeletonAssetPtr Skeleton;
    const AnimationGraphProfile* GraphProfile = nullptr;

    ResolvedClipRef SingleClip{};
    ResolvedClipRef IdleClip{};
    ResolvedClipRef WalkClip{};
    ResolvedClipRef RunClip{};
    ResolvedClipRef JumpClip{};
    ResolvedClipRef OverrideClip{};

    std::vector<EvaluateSampleInput> GraphSamples2D;
    ResolvedClipRef ActiveStateClip{};
    std::vector<ResolvedClipRef> MovingStateClips;
    f32 MovingStateSpeedMps = 0.0f;
    f32 FallStartSec = 0.0f;
    bool ActiveStateLooping = false;
    bool ActiveStateExtractsRootMotion = false;
    std::string ActiveStateOnFinish;

    // Motion matching of the Grounded state (null database = off or still loading: the 2D blend space plays).
    std::vector<ResolvedClipRef> MotionClips;
    std::shared_ptr<const MotionDatabase> MotionDatabasePtr;
    const MotionMatchingDescription* MotionSettings = nullptr;
    // Turn-around clips; empty until every one is loaded.
    std::vector<ResolvedClipRef> TurnAroundClips;
    std::array<bool, 2> TurnAroundContacts{false, false};

    ResolvedClipRef UpperLayerClip{};
    bool UpperLayerAdditive = false;
    bool UpperLayerLooping = true;
    f32 UpperSpineFeather = 0.45f;
    f32 UpperChestFeather = 0.85f;

    // SpringBone secondary physics (nullptr SpringComponent = not simulated this evaluation).
    const SpringBoneComponent* SpringComponent = nullptr;
    const SpringBoneTuningParams* SpringTuning = nullptr;
    f32 TickDeltaSec = 0.0f;
    f64 SpringSimTimeSec = 0.0;
};

thread_local AnimationWorkerScratch WorkerScratch;
thread_local MmdSolveScratch MmdWorkerScratch;
// Per-chain IK on / off of the evaluated clip (empty = every chain on).
thread_local std::vector<u8> MmdIkEnabledScratch;

void SampleResolvedClip(
    const asset::SkeletonAssetData& TargetSkeleton,
    const ResolvedClipRef& Ref,
    f32 TimeSec,
    bool Looping,
    std::vector<JointLocalTransform>& OutPose,
    AnimationWorkerScratch& Scratch,
    std::vector<ActiveMorphWeightEntry>* OptionalOutMorphs = nullptr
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

// True when both refer to the same shared object (or are both empty); never compares raw addresses.
template <typename T>
bool SameOwner(const std::weak_ptr<T>& Cached, const std::shared_ptr<T>& Current) noexcept {
    return !Cached.owner_before(Current) && !Current.owner_before(Cached);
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

// Samples a motion matching database clip and moves its root to the model origin facing +Z (the capsule carries
// the travel).
void SampleMotionMatchingClip(
    const EvaluationWorkItem& Item,
    usize ClipIndex,
    f32 TimeSec,
    std::vector<JointLocalTransform>& OutPose,
    AnimationWorkerScratch& Scratch
) {
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const usize Source = Item.MotionDatabasePtr->Clips[ClipIndex].SourceIndex;
    SampleResolvedClip(Skeleton, Item.MotionClips[Source], TimeSec, false, OutPose, Scratch, nullptr);
    const i32 Hips = Item.State->Joints.Hips;
    if (Hips < 0 || std::cmp_greater_equal(Hips, OutPose.size())) {
        return;
    }
    ComputeModelAndSkinningMatrices(
        Skeleton,
        OutPose,
        Scratch.SourceModelMatrices,
        Item.State->SkinningMatrices,
        Scratch.VisitState
    );
    const MotionRoot Root = ComputeMotionRoot(
        Scratch.SourceModelMatrices[static_cast<usize>(Hips)],
        Item.MotionDatabasePtr->HipsBindModelRotation
    );
    RemoveMotionRoot(Skeleton, Hips, Root, Scratch.SourceModelMatrices, OutPose);
}

// Capsule velocity, its extrapolated goal and the entity's turn rate, measured into the carried state.
MotionTrajectoryQuery PredictEntityTrajectory(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const core::Vec2 Velocity = Item.Animator->LocalMoveVelocity;
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Vec3{0.0f, 0.0f, 1.0f};
    const f32 YawRad = std::atan2(Forward.x, Forward.z);
    core::Vec2 Acceleration{0.0f, 0.0f};
    if (Motion.HasPrevious && SafeDeltaSec > 1e-5f) {
        Acceleration = (Velocity - Motion.PreviousVelocityMps) / SafeDeltaSec;
        const f32 MeasuredRate = WrapAnglePi(YawRad - Motion.PreviousYawRad) / SafeDeltaSec;
        // Light smoothing: one tick of turn noise must not bend the whole predicted path.
        Motion.YawRateRadPerSec += (MeasuredRate - Motion.YawRateRadPerSec) * std::min(1.0f, SafeDeltaSec * 20.0f);
    }
    if (SafeDeltaSec > 0.0f || !Motion.HasPrevious) {
        Motion.PreviousVelocityMps = Velocity;
        Motion.PreviousYawRad = YawRad;
        Motion.HasPrevious = true;
    }
    const core::Vec2 Goal = Velocity + Acceleration * Settings.AccelerationLookaheadSec;
    return PredictMotionTrajectory(
        Velocity,
        Goal,
        Settings.VelocityHalfLifeSec,
        Motion.YawRateRadPerSec,
        Settings.TurnHalfLifeSec
    );
}

// Grounded pose by motion matching: advance the playing clip, search the database every SearchIntervalSec (or when
// the clip runs out of searchable frames) and jump to a cheaper frame with an inertialized transition.
void SampleMotionMatchingPose(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    AnimationRuntimeComponent& Run = *Item.Carried;
    MotionMatchingState& Motion = Run.MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const MotionTrajectoryQuery Trajectory = PredictEntityTrajectory(Item, SafeDeltaSec);

    const bool ClipValid =
        Motion.Active && Motion.ClipIndex >= 0 && std::cmp_less(Motion.ClipIndex, Database.Clips.size());
    // Clip seconds per second of the variant playing.
    const f32 TimeScale = ClipValid ? Database.Clips[static_cast<usize>(Motion.ClipIndex)].Variant.TimeScale : 1.0f;
    if (ClipValid) {
        Motion.ClipTimeSec += SafeDeltaSec * TimeScale;
        Motion.SinceSearchSec += SafeDeltaSec;
    }
    i64 CurrentFrame =
        ClipValid ? FindMotionFrame(Database, static_cast<u32>(Motion.ClipIndex), Motion.ClipTimeSec) : i64{-1};
    const bool OutOfFrames = CurrentFrame < 0 ||
        Motion.ClipTimeSec >
            Database.Frames[static_cast<usize>(CurrentFrame)].TimeSec + TimeScale / Database.SampleRateHz;
    if (!ClipValid || OutOfFrames || Motion.SinceSearchSec >= Settings.SearchIntervalSec) {
        std::array<f32, MotionFeatureCount> Query{};
        BuildMotionQuery(
            Database,
            CurrentFrame >= 0 ? static_cast<usize>(CurrentFrame) : Database.Frames.size(),
            Trajectory,
            Query
        );
        const f32 CurrentCost = (CurrentFrame >= 0 && !OutOfFrames)
            ? MotionFrameCost(Database, Query, static_cast<usize>(CurrentFrame))
            : std::numeric_limits<f32>::infinity();
        const MotionSearchResult Best =
            SearchMotionDatabase(Database, Query, ClipValid ? Motion.ClipIndex : -1, Motion.ClipTimeSec, 0.2f);
        Motion.SinceSearchSec = 0.0f;
        Motion.LastCost = std::isfinite(CurrentCost) ? CurrentCost : Best.Cost;
        if (Best.FrameIndex >= 0 && Best.Cost < CurrentCost - Settings.MinCostImprovement) {
            const MotionDatabaseFrame& Target = Database.Frames[static_cast<usize>(Best.FrameIndex)];
            if (ClipValid && !Run.LocalPoses.empty() && SafeDeltaSec > 0.0f) {
                // Source velocity: the old clip's own motion over this tick, carried onto the pose last shown.
                SampleMotionMatchingClip(
                    Item,
                    static_cast<usize>(Motion.ClipIndex),
                    Motion.ClipTimeSec,
                    Scratch.PoseA,
                    Scratch
                );
                SampleMotionMatchingClip(
                    Item,
                    static_cast<usize>(Motion.ClipIndex),
                    std::max(0.0f, Motion.ClipTimeSec - SafeDeltaSec * TimeScale),
                    Scratch.PoseB,
                    Scratch
                );
                const std::vector<JointLocalTransform>& Shown = Run.TransitionSourcePose();
                Scratch.PoseC = Shown;
                for (usize Joint = 0;
                     Joint < std::min({Scratch.PoseC.size(), Scratch.PoseA.size(), Scratch.PoseB.size()});
                     ++Joint) {
                    JointLocalTransform& Previous = Scratch.PoseC[Joint];
                    Previous.Rotation = core::SafeNormalizeQuat(
                        Scratch.PoseB[Joint].Rotation * glm::inverse(Scratch.PoseA[Joint].Rotation) *
                        Shown[Joint].Rotation
                    );
                    Previous.Translation += Scratch.PoseB[Joint].Translation - Scratch.PoseA[Joint].Translation;
                }
                SampleMotionMatchingClip(Item, Target.ClipIndex, Target.TimeSec, Scratch.PoseD, Scratch);
                BeginPoseInertialization(Shown, Scratch.PoseC, Scratch.PoseD, SafeDeltaSec, Run.Inertialization);
            }
            Motion.ClipIndex = static_cast<i32>(Target.ClipIndex);
            Motion.ClipTimeSec = Target.TimeSec;
            Motion.LastCost = Best.Cost;
            Motion.JumpCount += ClipValid ? 1u : 0u;
            Motion.Active = true;
            CurrentFrame = Best.FrameIndex;
        }
    }
    if (!Motion.Active || Motion.ClipIndex < 0) {
        InitializeBindPose(*Item.Skeleton, Run.LocalPoses);
        return;
    }
    SampleMotionMatchingClip(Item, static_cast<usize>(Motion.ClipIndex), Motion.ClipTimeSec, Run.LocalPoses, Scratch);
    const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
    Item.State->LastActiveClipPath = Database.ClipPaths[Playing.SourceIndex];
    if (CurrentFrame >= 0) {
        // Planar speed the pose itself shows (for stride warping): the raw hips velocity feature of the frame
        // playing without the variant's stride scale, which stride warping adds back.
        const std::span<const f32> Row = Database.Row(static_cast<usize>(CurrentFrame));
        const usize X = MotionFeatureHipsVelocityOffset;
        const usize Z = MotionFeatureHipsVelocityOffset + 2;
        const f32 FeatureSpeedMps = std::hypot(
            Row[X] * Database.Scale[X] + Database.Offset[X],
            Row[Z] * Database.Scale[Z] + Database.Offset[Z]
        );
        Item.ClipSpeedMps = FeatureSpeedMps / Playing.Variant.StrideScale();
    }
}

// Eases the 2D blend weights toward their new values through two lags in a row, so a change of speed or direction
// starts and ends softly however close together the blend space's clips are.
void SmoothBlendWeights(f32 HalfLifeSec, f32 DeltaSec, AnimationRuntimeComponent& Run, std::vector<f32>& InOutWeights) {
    if (HalfLifeSec <= 1e-4f || Run.BlendWeights.size() != InOutWeights.size()) {
        Run.BlendWeights = InOutWeights;
        Run.BlendWeightsLeading = InOutWeights;
        return;
    }
    const f32 Follow = 1.0f - std::exp2(-std::max(0.0f, DeltaSec) / HalfLifeSec);
    for (usize Index = 0; Index < InOutWeights.size(); ++Index) {
        Run.BlendWeightsLeading[Index] += (InOutWeights[Index] - Run.BlendWeightsLeading[Index]) * Follow;
        Run.BlendWeights[Index] += (Run.BlendWeightsLeading[Index] - Run.BlendWeights[Index]) * Follow;
    }
    InOutWeights = Run.BlendWeights;
}

// Turn-around clip pose at TimeSec with the clip's travel removed and the hips facing FacingYawRad (model space).
// Returns the clip's own yaw.
f32 SampleTurnAroundClip(
    const EvaluationWorkItem& Item,
    usize ClipIndex,
    f32 TimeSec,
    f32 FacingYawRad,
    std::vector<JointLocalTransform>& OutPose,
    AnimationWorkerScratch& Scratch
) {
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const i32 Hips = Item.State->Joints.Hips;
    SampleResolvedClip(Skeleton, Item.TurnAroundClips[ClipIndex], TimeSec, false, OutPose, Scratch, nullptr);
    ComputeModelAndSkinningMatrices(
        Skeleton,
        OutPose,
        Scratch.SourceModelMatrices,
        Item.State->SkinningMatrices,
        Scratch.VisitState
    );
    MotionRoot Root =
        ComputeMotionRoot(Scratch.SourceModelMatrices[static_cast<usize>(Hips)], BindModelRotation(Skeleton, Hips));
    const f32 ClipYawRad = Root.YawRad;
    Root.YawRad -= FacingYawRad;
    RemoveMotionRoot(Skeleton, Hips, Root, Scratch.SourceModelMatrices, OutPose);
    return ClipYawRad;
}

// Feet of Pose (and their velocity since PreviousPose) around the point under the hips.
FootPoseFeature MeasureFootPose(
    const EvaluationWorkItem& Item,
    std::span<const JointLocalTransform> Pose,
    std::span<const JointLocalTransform> PreviousPose,
    f32 DeltaSec,
    AnimationWorkerScratch& Scratch
) {
    const auto& Joints = Item.State->Joints;
    const auto Measure = [&](std::span<const JointLocalTransform> Source) {
        ComputeModelAndSkinningMatrices(
            *Item.Skeleton,
            Source,
            Scratch.SourceModelMatrices,
            Item.State->SkinningMatrices,
            Scratch.VisitState
        );
        const core::Vec3 Hips{Scratch.SourceModelMatrices[static_cast<usize>(Joints.Hips)][3]};
        const core::Vec3 Ground{Hips.x, 0.0f, Hips.z};
        return std::array<core::Vec3, 2>{
            core::Vec3{Scratch.SourceModelMatrices[static_cast<usize>(Joints.LeftFoot)][3]} - Ground,
            core::Vec3{Scratch.SourceModelMatrices[static_cast<usize>(Joints.RightFoot)][3]} - Ground,
        };
    };
    FootPoseFeature Feature;
    Feature.PositionsM = Measure(Pose);
    const std::array<core::Vec3, 2> Previous = Measure(PreviousPose);
    for (usize Foot = 0; Foot < Previous.size(); ++Foot) {
        Feature.VelocitiesMps[Foot] = (Feature.PositionsM[Foot] - Previous[Foot]) / std::max(DeltaSec, 1e-4f);
    }
    return Feature;
}

// The clip that turns the way the character goes and the entry time whose feet are closest to the pose shown.
void StartTurnAround(EvaluationWorkItem& Item, f32 TurnRad, f32 SafeDeltaSec) {
    constexpr f32 EntryWindowSec = 0.3f;
    constexpr f32 EntryStepSec = 1.0f / 30.0f;
    AnimationWorkerScratch& Scratch = WorkerScratch;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const f32 Sign = TurnRad >= 0.0f ? 1.0f : -1.0f;
    const FootPoseFeature Shown =
        MeasureFootPose(Item, Run.TransitionSourcePose(), Run.PreviousLocalPoses, SafeDeltaSec, Scratch);
    f32 BestDistanceM = std::numeric_limits<f32>::infinity();
    TurnAroundState Best{};
    // Walk clips come first, run clips after them.
    const TurnAroundDescription& Settings = Item.GraphProfile->TurnAround;
    const bool Running = !Settings.RunClips.empty() && Item.Animator->LocomotionSpeedMps >= Settings.RunSpeedMps;
    const usize FirstClip = Running ? Settings.Clips.size() : 0u;
    const usize EndClip = Running ? Item.TurnAroundClips.size() : Settings.Clips.size();
    for (usize ClipIndex = FirstClip; ClipIndex < EndClip; ++ClipIndex) {
        const f32 ClipSec = Item.TurnAroundClips[ClipIndex].Clip->DurationSec;
        const f32 StartYaw = SampleTurnAroundClip(Item, ClipIndex, 0.0f, 0.0f, Scratch.PoseA, Scratch);
        const f32 MiddleYaw = SampleTurnAroundClip(Item, ClipIndex, ClipSec * 0.5f, 0.0f, Scratch.PoseA, Scratch);
        if (WrapAnglePi(MiddleYaw - StartYaw) * Sign <= 0.0f) {
            continue;
        }
        const auto EntrySteps = static_cast<i32>(std::min(EntryWindowSec, ClipSec * 0.4f) / EntryStepSec);
        for (i32 Step = 1; Step < EntrySteps; ++Step) {
            const f32 TimeSec = static_cast<f32>(Step) * EntryStepSec;
            SampleTurnAroundClip(Item, ClipIndex, TimeSec, 0.0f, Scratch.PoseA, Scratch);
            SampleTurnAroundClip(Item, ClipIndex, TimeSec - EntryStepSec, 0.0f, Scratch.PoseB, Scratch);
            const FootPoseFeature Entry = MeasureFootPose(Item, Scratch.PoseA, Scratch.PoseB, EntryStepSec, Scratch);
            const f32 DistanceM = FootPoseDistanceM(Shown, Entry);
            if (DistanceM < BestDistanceM) {
                BestDistanceM = DistanceM;
                Best = TurnAroundState{
                    .Active = true,
                    .ClipIndex = static_cast<i32>(ClipIndex),
                    .StartTimeSec = TimeSec,
                };
            }
        }
    }
    if (Best.Active) {
        const core::Vec3 Forward = Item.EntityWorldRotation * core::Vec3{0.0f, 0.0f, 1.0f};
        Best.StartYawRad = std::atan2(Forward.x, Forward.z);
        Best.TurnYawRad = TurnRad;
        Run.TurnAround = Best;
    }
}

// On the tick a state starts: where its clip starts. A character already on the way down skips the take-off.
f32 StateStartSec(const EvaluationWorkItem& Item) {
    const LocomotionAdjustmentState& Motion = Item.Carried->Locomotion;
    const bool Falling =
        Motion.HasPreviousEntity && Item.EntityWorldPosition.OffsetFrom(Motion.PreviousEntityWorld).y < -1e-3f;
    return Falling ? Item.FallStartSec : 0.0f;
}

// On the tick a state starts: the moving clip whose first pose continues the feet shown, or -1 for the normal clip.
i32 ChooseMovingStateClip(const EvaluationWorkItem& Item, f32 StartSec, f32 SafeDeltaSec) {
    constexpr f32 StepSec = 1.0f / 60.0f;
    const AnimationRuntimeComponent& Run = *Item.Carried;
    const auto& Joints = Item.State->Joints;
    const usize JointCount = Item.Skeleton->Joints.size();
    if (Item.Animator->LocomotionSpeedMps < Item.MovingStateSpeedMps || Joints.Hips < 0 || Joints.LeftFoot < 0 ||
        Joints.RightFoot < 0 || Run.TransitionSourcePose().size() != JointCount ||
        Run.PreviousLocalPoses.size() != JointCount) {
        return -1;
    }
    AnimationWorkerScratch& Scratch = WorkerScratch;
    const FootPoseFeature Shown =
        MeasureFootPose(Item, Run.TransitionSourcePose(), Run.PreviousLocalPoses, SafeDeltaSec, Scratch);
    i32 Best = -1;
    f32 BestDistanceM = std::numeric_limits<f32>::infinity();
    for (usize Index = 0; Index < Item.MovingStateClips.size(); ++Index) {
        const ResolvedClipRef& Ref = Item.MovingStateClips[Index];
        if (!Ref.Clip) {
            continue;
        }
        SampleResolvedClip(*Item.Skeleton, Ref, StartSec, false, Scratch.PoseA, Scratch, nullptr);
        SampleResolvedClip(*Item.Skeleton, Ref, StartSec + StepSec, false, Scratch.PoseB, Scratch, nullptr);
        const f32 DistanceM =
            FootPoseDistanceM(Shown, MeasureFootPose(Item, Scratch.PoseB, Scratch.PoseA, StepSec, Scratch));
        if (DistanceM < BestDistanceM) {
            BestDistanceM = DistanceM;
            Best = static_cast<i32>(Index);
        }
    }
    return Best;
}

// Velocity the blend space is asked for. A character with somewhere to go turns to face it, so it takes forward steps;
// stride warping points them along the actual travel until the turn is done.
core::Vec2 BlendSpaceVelocity(const AnimatorComponent& Animation) {
    const core::Vec2& VelocityMps = Animation.LocalMoveVelocity;
    if (glm::dot(VelocityMps, VelocityMps) <= 1e-4f && Animation.LocomotionSpeedMps > 0.02f) {
        return {0.0f, Animation.LocomotionSpeedMps};
    }
    return glm::length(Animation.LocalMoveIntent) > 0.05f ? core::Vec2{0.0f, glm::length(VelocityMps)} : VelocityMps;
}

// The walk cycle phase whose feet continue the last pose of a finished turn or jump. With Standing, only where the
// feet are counts: the character starts to walk with one foot planted and the other passing it.
void MatchPhaseToShownPose(EvaluationWorkItem& Item, f32 SafeDeltaSec, bool Standing = false) {
    constexpr i32 PhaseSteps = 24;
    constexpr f32 TurningStartRad = 0.35f;
    AnimationWorkerScratch& Scratch = WorkerScratch;
    AnimationRuntimeComponent& Run = *Item.Carried;
    usize Strongest = Item.GraphSamples2D.size();
    for (usize Index = 0; Index < std::min(Run.BlendWeights.size(), Item.GraphSamples2D.size()); ++Index) {
        if (glm::length(Item.GraphSamples2D[Index].VelocityLocal) > 0.1f && Item.GraphSamples2D[Index].Ref.Clip &&
            (Strongest == Item.GraphSamples2D.size() || Run.BlendWeights[Index] > Run.BlendWeights[Strongest])) {
            Strongest = Index;
        }
    }
    if (Run.BlendWeights.empty() || Standing) {
        // Coming from another state or from standing: the cycle closest to the current velocity.
        const core::Vec2 VelocityMps = BlendSpaceVelocity(*Item.Animator);
        f32 ClosestMps = std::numeric_limits<f32>::infinity();
        for (usize Index = 0; Index < Item.GraphSamples2D.size(); ++Index) {
            const EvaluateSampleInput& Sample = Item.GraphSamples2D[Index];
            const f32 OffMps = glm::length(Sample.VelocityLocal - VelocityMps);
            if (glm::length(Sample.VelocityLocal) > 0.1f && Sample.Ref.Clip && OffMps < ClosestMps) {
                ClosestMps = OffMps;
                Strongest = Index;
            }
        }
    }
    if (Strongest == Item.GraphSamples2D.size()) {
        return;
    }
    const FootPoseFeature Shown =
        MeasureFootPose(Item, Run.TransitionSourcePose(), Run.PreviousLocalPoses, SafeDeltaSec, Scratch);
    const ResolvedClipRef Ref = Item.GraphSamples2D[Strongest].Ref;
    f32 BestDistanceM = std::numeric_limits<f32>::infinity();
    for (i32 Step = 0; Step < PhaseSteps; ++Step) {
        const f32 Phase = static_cast<f32>(Step) / static_cast<f32>(PhaseSteps);
        const f32 TimeSec = Phase * Ref.Clip->DurationSec;
        SampleResolvedClip(*Item.Skeleton, Ref, TimeSec, true, Scratch.PoseA, Scratch, nullptr);
        SampleResolvedClip(
            *Item.Skeleton,
            Ref,
            TimeSec + Ref.Clip->DurationSec - SafeDeltaSec,
            true,
            Scratch.PoseB,
            Scratch,
            nullptr
        );
        FootPoseFeature Candidate = MeasureFootPose(Item, Scratch.PoseA, Scratch.PoseB, SafeDeltaSec, Scratch);
        if (Standing) {
            const core::Vec2& Intent = Item.Animator->LocalMoveIntent;
            const usize Outer = Intent.x > 0.0f ? 0u : 1u;
            // A start that turns steps out with the foot on that side, so the legs do not cross.
            if (std::abs(RemainingTurnRad(Intent)) > TurningStartRad &&
                Candidate.VelocitiesMps[Outer].z <= Candidate.VelocitiesMps[1u - Outer].z) {
                continue;
            }
            Candidate.VelocitiesMps = Shown.VelocitiesMps;
        }
        const f32 DistanceM = FootPoseDistanceM(Shown, Candidate);
        if (DistanceM < BestDistanceM) {
            BestDistanceM = DistanceM;
            Item.Animator->NormalizedPhase = Phase;
        }
    }
}

// Walking off from standing starts the walk cycle at the step the standing feet can take.
void MatchFirstStep(EvaluationWorkItem& Item, const core::Vec2& VelocityMps, f32 SafeDeltaSec) {
    constexpr f32 StartSpeedMps = 0.05f;
    constexpr f32 StandingWeight = 0.001f;
    const AnimationRuntimeComponent& Run = *Item.Carried;
    const auto& Joints = Item.State->Joints;
    const usize JointCount = Item.Skeleton->Joints.size();
    if (SafeDeltaSec <= 0.0f || glm::length(VelocityMps) < StartSpeedMps ||
        Run.BlendWeights.size() != Item.GraphSamples2D.size() || Joints.Hips < 0 || Joints.LeftFoot < 0 ||
        Joints.RightFoot < 0 || Run.TransitionSourcePose().size() != JointCount ||
        Run.PreviousLocalPoses.size() != JointCount) {
        return;
    }
    f32 MovingWeight = 0.0f;
    for (usize Index = 0; Index < Run.BlendWeights.size(); ++Index) {
        MovingWeight += glm::length(Item.GraphSamples2D[Index].VelocityLocal) > 0.1f ? Run.BlendWeights[Index] : 0.0f;
    }
    if (MovingWeight < StandingWeight) {
        MatchPhaseToShownPose(Item, SafeDeltaSec, true);
    }
}

// Starts, advances and ends the turn-around clip; runs before the pose is sampled, so a change can snapshot the
// pose last shown for the inertialized transition.
void UpdateTurnAround(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    AnimationRuntimeComponent& Run = *Item.Carried;
    const auto& Joints = Item.State->Joints;
    const AnimatorComponent& Animation = *Item.Animator;
    const bool Usable = !Item.TurnAroundClips.empty() && Run.ActiveState == LocomotionAnimationState::Grounded &&
        Animation.Mode == AnimationPlaybackMode::AnimationGraph && !Run.PendingInertialization && Joints.Hips >= 0 &&
        Joints.LeftFoot >= 0 && Joints.RightFoot >= 0 && Run.LocalPoses.size() == Item.Skeleton->Joints.size() &&
        Run.PreviousLocalPoses.size() == Run.LocalPoses.size() && Item.MotionDatabasePtr == nullptr &&
        // A hot reload may have taken clips away.
        std::cmp_less(Run.TurnAround.ClipIndex, Item.TurnAroundClips.size());
    if (!Usable) {
        Run.TurnAround = TurnAroundState{};
        return;
    }
    if (SafeDeltaSec <= 0.0f) {
        return;
    }
    const TurnAroundDescription& Settings = Item.GraphProfile->TurnAround;
    const core::Vec2 Intent = Animation.LocalMoveIntent;
    const bool HasIntent = glm::length(Intent) > 0.05f;
    const f32 IntentTurnRad = RemainingTurnRad(Intent);
    const bool WasActive = Run.TurnAround.Active;
    Run.TurnAround.ElapsedSec += SafeDeltaSec;
    if (WasActive) {
        const core::Vec3 Forward = Item.EntityWorldRotation * core::Vec3{0.0f, 0.0f, 1.0f};
        const f32 GoalErrorRad = WrapAnglePi(
            std::atan2(Forward.x, Forward.z) + IntentTurnRad - Run.TurnAround.StartYawRad - Run.TurnAround.TurnYawRad
        );
        const bool Changed = !HasIntent || std::abs(GoalErrorRad) > glm::radians(40.0f);
        if (Changed || Run.TurnAround.ElapsedSec >= Settings.DurationSec) {
            Run.TurnAround = TurnAroundState{};
            MatchPhaseToShownPose(Item, SafeDeltaSec);
        }
    }
    // Moving one way and asked to go the other: a start from rest that has to turn first is not a turn-around.
    const bool Opposed = glm::dot(Animation.LocalMoveVelocity, Intent) < 0.0f;
    // The clips turn upright: over crouched legs they would leave a planted foot out of reach.
    const bool Crouching = Item.Crouch != nullptr && Item.Crouch->Enabled && Item.Crouch->Crouching;
    if (!Run.TurnAround.Active && !Crouching && HasIntent && Opposed &&
        Animation.LocomotionSpeedMps >= Settings.MinSpeedMps &&
        std::abs(IntentTurnRad) >= glm::radians(Settings.MinAngleDeg.Value)) {
        StartTurnAround(Item, IntentTurnRad, SafeDeltaSec);
    }
    if (WasActive != Run.TurnAround.Active) {
        Run.FrozenTransitionPose = Run.TransitionSourcePose();
        Run.PendingInertialization = true;
        Run.TurnAround.OwnsTransition = true;
    }
}

// Feet [left, right] that stand still on the clip's own ground at TimeSec.
std::array<bool, 2> FindClipContacts(
    const EvaluationWorkItem& Item,
    const ResolvedClipRef& Clip,
    f32 TimeSec,
    AnimationWorkerScratch& Scratch
) {
    constexpr f32 StepSec = 1.0f / 60.0f;
    constexpr f32 MaxSpeedMps = 0.7f;
    constexpr f32 MaxBallHeightM = 0.07f;
    const auto& Joints = Item.State->Joints;
    const std::array<i32, 2> Balls{
        Joints.LeftToes >= 0 ? Joints.LeftToes : Joints.LeftFoot,
        Joints.RightToes >= 0 ? Joints.RightToes : Joints.RightFoot,
    };
    const auto Measure = [&](f32 AtSec) {
        SampleResolvedClip(*Item.Skeleton, Clip, AtSec, false, Scratch.PoseA, Scratch, nullptr);
        ComputeModelAndSkinningMatrices(
            *Item.Skeleton,
            Scratch.PoseA,
            Scratch.SourceModelMatrices,
            Item.State->SkinningMatrices,
            Scratch.VisitState
        );
        return std::array<core::Vec3, 2>{
            core::Vec3{Scratch.SourceModelMatrices[static_cast<usize>(Balls[0])][3]},
            core::Vec3{Scratch.SourceModelMatrices[static_cast<usize>(Balls[1])][3]},
        };
    };
    const std::array<core::Vec3, 2> Before = Measure(std::max(0.0f, TimeSec - StepSec));
    const std::array<core::Vec3, 2> Now = Measure(TimeSec);
    std::array<bool, 2> Contacts{};
    for (usize Foot = 0; Foot < Contacts.size(); ++Foot) {
        const core::Vec3 Moved = Now[Foot] - Before[Foot];
        Contacts[Foot] = Now[Foot].y <= MaxBallHeightM && std::hypot(Moved.x, Moved.z) <= MaxSpeedMps * StepSec;
    }
    return Contacts;
}

// Replaces the blend space pose while a turn-around plays.
void ApplyTurnAroundPose(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    const TurnAroundState& Turn = Item.Carried->TurnAround;
    if (!Turn.Active) {
        if (Turn.OwnsTransition) {
            // Stride warping was off during the turn: bring it back over the blend instead of in one tick.
            constexpr f32 ReturnSec = 0.25f;
            Item.ClipSpeedMps = std::lerp(
                Item.Animator->LocomotionSpeedMps,
                Item.ClipSpeedMps,
                glm::smoothstep(0.0f, ReturnSec, Turn.ElapsedSec)
            );
        }
        return;
    }
    const auto ClipIndex = static_cast<usize>(Turn.ClipIndex);
    const f32 EndSec = Item.TurnAroundClips[ClipIndex].Clip->DurationSec;
    const f32 Fraction = std::clamp(Turn.ElapsedSec / Item.GraphProfile->TurnAround.DurationSec, 0.0f, 1.0f);
    const f32 TimeSec = Turn.StartTimeSec + (EndSec - Turn.StartTimeSec) * Fraction;
    const f32 Sign = Turn.TurnYawRad >= 0.0f ? 1.0f : -1.0f;
    const f32 StartYaw = SampleTurnAroundClip(Item, ClipIndex, Turn.StartTimeSec, 0.0f, Scratch.PoseA, Scratch);
    const f32 EndYaw = SampleTurnAroundClip(Item, ClipIndex, EndSec, 0.0f, Scratch.PoseA, Scratch);
    const f32 NowYaw = SampleTurnAroundClip(Item, ClipIndex, TimeSec, 0.0f, Scratch.PoseA, Scratch);
    const f32 ClipTurnRad = ContinuousTurnRad(EndYaw, StartYaw, Sign);
    const f32 Progress = ContinuousTurnRad(NowYaw, StartYaw, Sign) / (Sign * std::max(0.5f, Sign * ClipTurnRad));
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Vec3{0.0f, 0.0f, 1.0f};
    const f32 FacingYaw = Turn.StartYawRad + Turn.TurnYawRad * Progress - std::atan2(Forward.x, Forward.z);
    SampleTurnAroundClip(Item, ClipIndex, TimeSec, FacingYaw, Item.Carried->LocalPoses, Scratch);
    Item.TurnAroundContacts = FindClipContacts(Item, Item.TurnAroundClips[ClipIndex], TimeSec, Scratch);
    Item.ClipSpeedMps = 0.0f;  // the clip's own steps: no stride warping
}

// AnimationGraph mode: 2D blend space (or motion matching) while grounded, otherwise the active state clip.
void SampleAnimationGraphPose(
    EvaluationWorkItem& Item,
    f32 SafeDeltaSec,
    f32 PreviousNormalizedPhase,
    bool& ExtractRootThisTick,
    ResolvedClipRef& RootMotionClipRef,
    f32& RootPreviousEvaluationTime,
    f32& RootCurrentEvaluationTime,
    bool& RootLooping,
    bool& CheckStateOnFinish
) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    EntityAnimationRuntimeState& State = *Item.State;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    AnimatorComponent& Animation = *Item.Animator;

    if (Run.ActiveState != LocomotionAnimationState::Grounded) {
        // Leaving Grounded ends the motion matching playback: coming back starts with a fresh search.
        Run.MotionMatching.Active = false;
        Run.BlendWeights.clear();
    } else if (Item.MotionDatabasePtr && !Item.MotionDatabasePtr->IsEmpty() && Item.MotionSettings != nullptr) {
        SampleMotionMatchingPose(Item, SafeDeltaSec);
        return;
    }
    if (Run.ActiveState == LocomotionAnimationState::Grounded && !Item.GraphSamples2D.empty()) {
        const core::Vec2 QueryVelocity = BlendSpaceVelocity(Animation);
        MatchFirstStep(Item, QueryVelocity, SafeDeltaSec);
        EvaluateBlendSpace2DWeights(Item.GraphProfile->LocomotionSamples2D, QueryVelocity, Scratch.BlendWeights);
        SmoothBlendWeights(Item.GraphProfile->BlendWeightHalfLifeSec, SafeDeltaSec, Run, Scratch.BlendWeights);
        State.LastBlendWeights2D = Scratch.BlendWeights;
        State.LastBlendClips2D.reserve(Item.GraphProfile->LocomotionSamples2D.size());
        for (const BlendSpaceSample2D& SampleDescription : Item.GraphProfile->LocomotionSamples2D) {
            State.LastBlendClips2D.push_back(SampleDescription.ClipPath);
        }

        core::Vec2 BlendedClipVelocity{0.0f, 0.0f};
        for (usize SIndex = 0; SIndex < std::min(Scratch.BlendWeights.size(), Item.GraphSamples2D.size()); ++SIndex) {
            BlendedClipVelocity += Scratch.BlendWeights[SIndex] * Item.GraphSamples2D[SIndex].VelocityLocal;
        }
        Item.ClipSpeedMps = glm::length(BlendedClipVelocity);
        if (Item.ClipSpeedMps > 0.1f) {
            Item.ClipDirection = BlendedClipVelocity / Item.ClipSpeedMps;
        }

        // Phase-synchronized cycle duration across active 2D blend space clips.
        f32 WeightedDuration = 0.0f;
        f32 MovingWeightSum = 0.0f;
        for (usize SIndex = 0; SIndex < std::min(Scratch.BlendWeights.size(), Item.GraphSamples2D.size()); ++SIndex) {
            const f32 W = Scratch.BlendWeights[SIndex];
            const EvaluateSampleInput& SIn = Item.GraphSamples2D[SIndex];
            if (W > 1e-4f && SIn.Ref.Clip && glm::length(SIn.VelocityLocal) > 0.1f &&
                SIn.Ref.Clip->DurationSec > 0.05f) {
                WeightedDuration += W * (SIn.Ref.Clip->DurationSec / std::max(0.1f, SIn.PlaybackScale));
                MovingWeightSum += W;
            }
        }
        const f32 EffectiveDuration = (MovingWeightSum > 1e-3f) ? (WeightedDuration / MovingWeightSum) : 1.0f;
        if (EffectiveDuration > 1e-4f && std::abs(SafeDeltaSec) > 0.0f) {
            Animation.NormalizedPhase = std::fmod(Animation.NormalizedPhase + (SafeDeltaSec / EffectiveDuration), 1.0f);
            if (Animation.NormalizedPhase < 0.0f) {
                Animation.NormalizedPhase += 1.0f;
            }
        }

        // Emit deterministic footstep/locomotion notifies when phase crosses threshold.
        const f32 PlanarSpeed = std::max(Animation.LocomotionSpeedMps, glm::length(QueryVelocity));
        if (SafeDeltaSec > 0.0f) {
            for (const AnimationNotifyTriggerDescription& Notify : Item.GraphProfile->LocomotionNotifies) {
                if (PlanarSpeed >= Notify.MinSpeedMps &&
                    DidPhaseCrossThreshold(
                        PreviousNormalizedPhase,
                        Animation.NormalizedPhase,
                        Notify.NormalizedPhase
                    )) {
                    State.LocalNotifies.push_back(
                        AnimationNotifyEvent{
                            .Entity = Item.Entity,
                            .EventName = Notify.EventName,
                            .NormalizedPhase = Animation.NormalizedPhase,
                            .LocomotionSpeedMps = PlanarSpeed,
                        }
                    );
                }
            }
        }

        // Multi-clip pose accumulation across non-zero 2D blend weights.
        bool InitializedAccumulated = false;
        f32 AccumulatedWeight = 0.0f;
        for (usize SIndex = 0; SIndex < std::min(Scratch.BlendWeights.size(), Item.GraphSamples2D.size()); ++SIndex) {
            const f32 W = Scratch.BlendWeights[SIndex];
            if (W <= 1e-4f) {
                continue;
            }
            const EvaluateSampleInput& SIn = Item.GraphSamples2D[SIndex];
            const bool IsStationary = glm::length(SIn.VelocityLocal) <= 0.1f;
            const f32 SampleTime = (IsStationary || !SIn.Ref.Clip)
                ? Animation.CurrentTimeSec
                : (Animation.NormalizedPhase * SIn.Ref.Clip->DurationSec);

            if (!InitializedAccumulated) {
                SampleResolvedClip(
                    Skeleton,
                    SIn.Ref,
                    SampleTime,
                    true,
                    Run.LocalPoses,
                    Scratch,
                    &Scratch.ClipMorphScratch
                );
                AccumulatedWeight = W;
                InitializedAccumulated = true;
            } else {
                SampleResolvedClip(Skeleton, SIn.Ref, SampleTime, true, Scratch.PoseA, Scratch, nullptr);
                const f32 NewAccumulated = AccumulatedWeight + W;
                const f32 Alpha = W / std::max(1e-6f, NewAccumulated);
                BlendLocalPoses(Run.LocalPoses, Scratch.PoseA, Alpha, Scratch.PoseB);
                Run.LocalPoses.swap(Scratch.PoseB);
                AccumulatedWeight = NewAccumulated;
            }
        }
        if (!InitializedAccumulated) {
            InitializeBindPose(Skeleton, Run.LocalPoses);
        }
        ApplyTurnAroundPose(Item);
    } else {
        const f32 PreviousStateTime = std::max(0.0f, Run.StateLocalTimeSec - SafeDeltaSec);
        SampleResolvedClip(
            Skeleton,
            Item.ActiveStateClip,
            Run.StateLocalTimeSec,
            Item.ActiveStateLooping,
            Run.LocalPoses,
            Scratch,
            &Scratch.ClipMorphScratch
        );
        if (Item.ActiveStateExtractsRootMotion) {
            ExtractRootThisTick = true;
        }
        RootMotionClipRef = Item.ActiveStateClip;
        RootPreviousEvaluationTime = PreviousStateTime;
        RootCurrentEvaluationTime = Run.StateLocalTimeSec;
        RootLooping = Item.ActiveStateLooping;
        CheckStateOnFinish = !Item.ActiveStateLooping && !Item.ActiveStateOnFinish.empty();
        if (Item.ActiveStateClip.Clip) {
            State.LastActiveClipPath = Item.ActiveStateClip.Clip->LogicalPath;
        }
    }
}

// 1D walk/run LocomotionBlend (with cross-rig retargeting + snapshot fade) and the jump / custom state / generic state
// clips.
void SampleLocomotionBlendPose(
    EvaluationWorkItem& Item,
    f32 SafeDeltaSec,
    bool& ExtractRootThisTick,
    ResolvedClipRef& RootMotionClipRef,
    f32& RootPreviousEvaluationTime,
    f32& RootCurrentEvaluationTime,
    bool& RootLooping,
    bool& CheckStateOnFinish
) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    EntityAnimationRuntimeState& State = *Item.State;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    AnimatorComponent& Animation = *Item.Animator;

    const f32 WalkDuration =
        (Item.WalkClip.Clip && Item.WalkClip.Clip->DurationSec > 0.05f) ? Item.WalkClip.Clip->DurationSec : 1.0f;
    const f32 RunDuration =
        (Item.RunClip.Clip && Item.RunClip.Clip->DurationSec > 0.05f) ? Item.RunClip.Clip->DurationSec : 0.65f;
    const f32 WalkRef = std::max(0.2f, Animation.WalkReferenceSpeedMps);
    const f32 RunRef = std::max(WalkRef + 0.2f, Animation.RunReferenceSpeedMps);
    const f32 RunRatio = std::clamp((Animation.LocomotionSpeedMps - WalkRef) / (RunRef - WalkRef), 0.0f, 1.0f);
    const f32 EffectiveCycleDuration = glm::mix(WalkDuration, RunDuration, RunRatio);
    if (EffectiveCycleDuration > 1e-4f && std::abs(SafeDeltaSec) > 0.0f) {
        Animation.NormalizedPhase =
            std::fmod(Animation.NormalizedPhase + (SafeDeltaSec / EffectiveCycleDuration), 1.0f);
        if (Animation.NormalizedPhase < 0.0f) {
            Animation.NormalizedPhase += 1.0f;
        }
    }

    if (Item.ActiveStateClip.Clip && Run.ActiveState != LocomotionAnimationState::Grounded &&
        Run.ActiveState != LocomotionAnimationState::Jumping) {
        const f32 PreviousStateTime = std::max(0.0f, Run.StateLocalTimeSec - SafeDeltaSec);
        SampleResolvedClip(
            Skeleton,
            Item.ActiveStateClip,
            Run.StateLocalTimeSec,
            Item.ActiveStateLooping,
            Run.LocalPoses,
            Scratch,
            &Scratch.ClipMorphScratch
        );
        if (Item.ActiveStateExtractsRootMotion) {
            ExtractRootThisTick = true;
        }
        RootMotionClipRef = Item.ActiveStateClip;
        RootPreviousEvaluationTime = PreviousStateTime;
        RootCurrentEvaluationTime = Run.StateLocalTimeSec;
        RootLooping = Item.ActiveStateLooping;
        CheckStateOnFinish = !Item.ActiveStateLooping && !Item.ActiveStateOnFinish.empty();
        State.LastActiveClipPath = Item.ActiveStateClip.Clip->LogicalPath;
    } else if (Run.ActiveState == LocomotionAnimationState::CustomState && Item.OverrideClip.Clip) {
        SampleResolvedClip(
            Skeleton,
            Item.OverrideClip,
            Animation.CurrentTimeSec,
            true,
            Run.LocalPoses,
            Scratch,
            &Scratch.ClipMorphScratch
        );
        State.LastActiveClipPath = Item.OverrideClip.Clip->LogicalPath;
    } else if (Run.ActiveState == LocomotionAnimationState::Jumping && Item.JumpClip.Clip) {
        SampleResolvedClip(
            Skeleton,
            Item.JumpClip,
            Run.StateLocalTimeSec,
            Animation.Looping,
            Run.LocalPoses,
            Scratch,
            &Scratch.ClipMorphScratch
        );
        State.LastActiveClipPath = Item.JumpClip.Clip->LogicalPath;
    } else {
        const f32 Speed =
            std::isfinite(Animation.LocomotionSpeedMps) ? std::max(0.0f, Animation.LocomotionSpeedMps) : 0.0f;
        Item.ClipSpeedMps = (Item.WalkClip.Clip || Item.RunClip.Clip) ? std::min(Speed, RunRef) : 0.0f;
        if (Speed <= 0.05f || (!Item.WalkClip.Clip && !Item.RunClip.Clip)) {
            SampleResolvedClip(
                Skeleton,
                Item.IdleClip,
                Animation.CurrentTimeSec,
                true,
                Run.LocalPoses,
                Scratch,
                &Scratch.ClipMorphScratch
            );
        } else if (Speed <= WalkRef) {
            const f32 Alpha = std::clamp(Speed / WalkRef, 0.0f, 1.0f);
            SampleResolvedClip(
                Skeleton,
                Item.IdleClip,
                Animation.CurrentTimeSec,
                true,
                Scratch.PoseA,
                Scratch,
                &Scratch.ClipMorphScratch
            );
            if (Item.WalkClip.Clip) {
                const f32 WalkTime = Animation.NormalizedPhase * Item.WalkClip.Clip->DurationSec;
                SampleResolvedClip(Skeleton, Item.WalkClip, WalkTime, true, Scratch.PoseB, Scratch, nullptr);
                BlendLocalPoses(Scratch.PoseA, Scratch.PoseB, Alpha, Run.LocalPoses);
            } else {
                Run.LocalPoses = Scratch.PoseA;
            }
        } else {
            const f32 Alpha = std::clamp((Speed - WalkRef) / (RunRef - WalkRef), 0.0f, 1.0f);
            if (Item.WalkClip.Clip) {
                const f32 WalkTime = Animation.NormalizedPhase * Item.WalkClip.Clip->DurationSec;
                SampleResolvedClip(Skeleton, Item.WalkClip, WalkTime, true, Scratch.PoseA, Scratch, nullptr);
            } else {
                InitializeBindPose(Skeleton, Scratch.PoseA);
            }
            if (Item.RunClip.Clip) {
                const f32 RunTime = Animation.NormalizedPhase * Item.RunClip.Clip->DurationSec;
                SampleResolvedClip(Skeleton, Item.RunClip, RunTime, true, Scratch.PoseB, Scratch, nullptr);
            } else {
                Scratch.PoseB = Scratch.PoseA;
            }
            BlendLocalPoses(Scratch.PoseA, Scratch.PoseB, Alpha, Run.LocalPoses);
        }
    }
}

// Extracts root motion translation + yaw deltas on Hips and locks the horizontal offset out of the visual pose.
void ExtractRootMotion(
    EvaluationWorkItem& Item,
    f32 SafeDeltaSec,
    ResolvedClipRef& RootMotionClipRef,
    f32& RootPreviousEvaluationTime,
    f32& RootCurrentEvaluationTime,
    bool& RootLooping
) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    EntityAnimationRuntimeState& State = *Item.State;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;

    const f32 ClipDuration = std::max(0.0f, RootMotionClipRef.Clip->DurationSec);
    const core::Quat HipsTPoseRotation =
        State.Joints.HasHipsTPose ? State.Joints.HipsTPoseModelRotation : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    // Clip-start (t = 0) Hips yaw: the character root has already turned by every yaw delta
    // extracted since that point, so each sampled translation segment must be re-based from
    // the clip's authoring frame into the current (already rotated) character frame.
    if (!State.RootYawBaseValid || !SameOwner(State.RootYawBaseClip, RootMotionClipRef.Clip) ||
        !SameOwner(State.RootYawBaseRigPair, RootMotionClipRef.RigPair)) {
        SampleResolvedClip(Skeleton, RootMotionClipRef, 0.0f, false, Scratch.PoseC, Scratch);
        State.RootYawBaseRad = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Scratch.PoseC);
        State.RootYawBaseClip = RootMotionClipRef.Clip;
        State.RootYawBaseRigPair = RootMotionClipRef.RigPair;
        State.RootYawBaseValid = true;
    }
    const f32 YBase = State.RootYawBaseRad;
    const core::Vec3 UpAxis{0.0f, 1.0f, 0.0f};
    // Clip-frame deltas are exact in the clip's authoring frame. At segment start the character
    // frame is already turned by (SegmentStartYaw - YBase) relative to that frame, so rotate back.
    const auto RebaseSegment = [&](const core::Vec3& ClipDelta, f32 SegmentStartYaw) -> core::Vec3 {
        return glm::angleAxis(-WrapAnglePi(SegmentStartYaw - YBase), UpAxis) * ClipDelta;
    };

    core::Vec3 TotalDelta{0.0f, 0.0f, 0.0f};
    f32 TotalYawDelta = 0.0f;
    if (ClipDuration > 1e-4f && SafeDeltaSec > 0.0f) {
        if (RootLooping) {
            f32 T0 = std::fmod(RootPreviousEvaluationTime, ClipDuration);
            if (T0 < 0.0f) {
                T0 += ClipDuration;
            }
            f32 T1 = std::fmod(RootCurrentEvaluationTime, ClipDuration);
            if (T1 < 0.0f) {
                T1 += ClipDuration;
            }
            SampleResolvedClip(Skeleton, RootMotionClipRef, T0, false, Scratch.PoseA, Scratch);
            const core::Vec3 P0 = ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Scratch.PoseA);
            const f32 Y0 = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Scratch.PoseA);
            if (T1 >= T0) {
                const core::Vec3 P1 = ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Run.LocalPoses);
                const f32 Y1 = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Run.LocalPoses);
                TotalDelta = RebaseSegment(P1 - P0, Y0);
                TotalYawDelta = WrapAnglePi(Y1 - Y0);
            } else {
                // Loop wrap: [T0 -> End] continues the previous cycle, [Start -> T1] begins a new
                // cycle whose authoring frame is the old one turned by the full-cycle yaw.
                SampleResolvedClip(Skeleton, RootMotionClipRef, ClipDuration, false, Scratch.PoseB, Scratch);
                SampleResolvedClip(Skeleton, RootMotionClipRef, 0.0f, false, Scratch.PoseC, Scratch);
                const core::Vec3 PEnd = ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Scratch.PoseB);
                const core::Vec3 PStart = ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Scratch.PoseC);
                const core::Vec3 P1 = ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Run.LocalPoses);
                const f32 YEnd = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Scratch.PoseB);
                const f32 YStart =
                    ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Scratch.PoseC);
                const f32 Y1 = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Run.LocalPoses);
                const f32 TailYaw = WrapAnglePi(YEnd - Y0);
                const core::Vec3 TailDelta = RebaseSegment(PEnd - P0, Y0);
                // The new cycle's authoring frame sits TailYaw ahead of this tick's character
                // frame (the tail turn is applied by the same root update).
                const core::Vec3 HeadDelta = glm::angleAxis(TailYaw, UpAxis) * RebaseSegment(P1 - PStart, YStart);
                TotalDelta = TailDelta + HeadDelta;
                TotalYawDelta = TailYaw + WrapAnglePi(Y1 - YStart);
            }
        } else {
            const f32 T0 = std::clamp(RootPreviousEvaluationTime, 0.0f, ClipDuration);
            const f32 T1 = std::clamp(RootCurrentEvaluationTime, 0.0f, ClipDuration);
            if (T1 > T0) {
                SampleResolvedClip(Skeleton, RootMotionClipRef, T0, false, Scratch.PoseA, Scratch);
                const core::Vec3 P0 = ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Scratch.PoseA);
                const core::Vec3 P1 = ExtractHipsTranslationFromPose(Skeleton, State.Joints.Hips, Run.LocalPoses);
                const f32 Y0 = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Scratch.PoseA);
                const f32 Y1 = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Run.LocalPoses);
                TotalDelta = RebaseSegment(P1 - P0, Y0);
                TotalYawDelta = WrapAnglePi(Y1 - Y0);
            }
        }
    }
    Run.PendingRootMotion.Active = true;
    Run.PendingRootMotion.LocalTranslationDelta += core::Vec3{TotalDelta.x, 0.0f, TotalDelta.z};
    Run.PendingRootMotion.YawDeltaRad += TotalYawDelta;

    const usize HipsU = (State.Joints.Hips >= 0 && std::cmp_less(State.Joints.Hips, Skeleton.Joints.size()))
        ? static_cast<usize>(State.Joints.Hips)
        : (Skeleton.RootJointIndex < Skeleton.Joints.size() ? Skeleton.RootJointIndex : 0u);
    if (HipsU < Run.LocalPoses.size()) {
        const core::Vec3 CurrentHipsModel =
            ExtractHipsTranslationFromPose(Skeleton, static_cast<i32>(HipsU), Run.LocalPoses);
        const core::Vec3 BindHipsModel = ExtractHipsBindModelPosition(Skeleton, HipsU);
        const core::Vec3 LockModelDelta{
            BindHipsModel.x - CurrentHipsModel.x,
            0.0f,
            BindHipsModel.z - CurrentHipsModel.z,
        };
        Run.LocalPoses[HipsU].Translation +=
            ModelDeltaToJointLocalDelta(Skeleton, HipsU, Run.LocalPoses, LockModelDelta);

        if (ClipDuration > 1e-4f) {
            const f32 YCurrent = ExtractHipsYawFromPose(Skeleton, State.Joints.Hips, HipsTPoseRotation, Run.LocalPoses);
            const f32 RelativeYaw = WrapAnglePi(YCurrent - YBase);
            if (std::abs(RelativeYaw) > 1e-4f) {
                core::Quat ParentRotation{1.0f, 0.0f, 0.0f, 0.0f};
                core::Vec3 UnusedScale{1.0f, 1.0f, 1.0f};
                EvaluateJointParentChain(Skeleton, HipsU, Run.LocalPoses, ParentRotation, UnusedScale);
                const core::Quat CurrentModelRotation = glm::normalize(ParentRotation * Run.LocalPoses[HipsU].Rotation);
                const core::Quat LockedModelRotation =
                    glm::normalize(glm::angleAxis(-RelativeYaw, core::Vec3{0.0f, 1.0f, 0.0f}) * CurrentModelRotation);
                Run.LocalPoses[HipsU].Rotation = glm::normalize(glm::inverse(ParentRotation) * LockedModelRotation);
            }
        }
    }
}

// Upper-body masked or additive layer blend (e.g. waving / aiming / hit recoil while moving), including
// automatic action-change reset and one-shot completion.
void ApplyUpperBodyLayer(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    EntityAnimationRuntimeState& State = *Item.State;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    AnimatorComponent& Animation = *Item.Animator;

    if (Animation.UpperBodyAction.empty() || Animation.UpperBodyWeight <= 1e-3f) {
        Run.ActiveUpperBodyAction.clear();
        Animation.UpperBodyTimeSec = 0.0f;
    } else if (Item.UpperLayerClip.Clip) {
        const f32 LayerDuration = std::max(0.0f, Item.UpperLayerClip.Clip->DurationSec);
        if (Animation.UpperBodyAction != Run.ActiveUpperBodyAction) {
            if (!Item.UpperLayerLooping && LayerDuration > 1e-4f && Animation.UpperBodyTimeSec >= LayerDuration) {
                Animation.UpperBodyTimeSec = 0.0f;
            }
            Run.ActiveUpperBodyAction = Animation.UpperBodyAction;
        }
        Animation.UpperBodyTimeSec += SafeDeltaSec;
        if (Item.UpperLayerLooping && std::abs(Animation.UpperBodyTimeSec) > 86400.0f) {
            Animation.UpperBodyTimeSec = std::fmod(Animation.UpperBodyTimeSec, 3600.0f);
        }
        BuildUpperBodyBoneMask(
            Skeleton,
            State.Avatar.get(),
            Item.UpperSpineFeather,
            Item.UpperChestFeather,
            Scratch.BoneMask
        );
        SampleResolvedClip(
            Skeleton,
            Item.UpperLayerClip,
            Animation.UpperBodyTimeSec,
            Item.UpperLayerLooping,
            Scratch.PoseC,
            Scratch,
            nullptr
        );
        std::span<const JointLocalTransform> AdditiveRef{};
        if (Item.UpperLayerAdditive) {
            SampleResolvedClip(Skeleton, Item.UpperLayerClip, 0.0f, false, Scratch.PoseD, Scratch, nullptr);
            AdditiveRef = Scratch.PoseD;
        }
        ApplyUpperBodyLayerBlend(
            Skeleton,
            Scratch.PoseC,
            Scratch.BoneMask,
            Animation.UpperBodyWeight,
            Item.UpperLayerAdditive,
            Run.LocalPoses,
            AdditiveRef
        );
        if (!Item.UpperLayerLooping && SafeDeltaSec > 0.0f && LayerDuration > 1e-4f &&
            Animation.UpperBodyTimeSec >= LayerDuration) {
            State.LocalNotifies.push_back(
                AnimationNotifyEvent{
                    .Entity = Item.Entity,
                    .EventName = "UpperBodyFinished:" + Animation.UpperBodyAction,
                    .NormalizedPhase = 1.0f,
                    .LocomotionSpeedMps = Animation.LocomotionSpeedMps,
                }
            );
            Animation.UpperBodyAction.clear();
            Animation.UpperBodyWeight = 0.0f;
            Animation.UpperBodyTimeSec = 0.0f;
            Run.ActiveUpperBodyAction.clear();
        }
    }
}

// Pelvis height compensation in model space (accounting for parent rot/scale), forward kinematics, then foot
// placement IK (outward knee pole swivel + ankle ground normal alignment, keeping authored swing-foot lift).
LocomotionJointIndices ToLocomotionJoints(const CachedHumanoidJoints& Joints) noexcept {
    return LocomotionJointIndices{
        .Hips = Joints.Hips,
        .Spine = Joints.Spine,
        .Chest = (Joints.Chest >= 0) ? Joints.Chest : Joints.UpperChest,
        .Neck = (Joints.Neck >= 0) ? Joints.Neck : Joints.Head,
        .LeftUpperArm = Joints.LeftUpperArm,
        .RightUpperArm = Joints.RightUpperArm,
        .LeftThigh = Joints.LeftThigh,
        .LeftCalf = Joints.LeftCalf,
        .LeftFoot = Joints.LeftFoot,
        .LeftToes = Joints.LeftToes,
        .RightThigh = Joints.RightThigh,
        .RightCalf = Joints.RightCalf,
        .RightFoot = Joints.RightFoot,
        .RightToes = Joints.RightToes,
    };
}

LocomotionFrameInfo MakeLocomotionFrame(const EvaluationWorkItem& Item) noexcept {
    const AnimatorComponent& Animation = *Item.Animator;
    const bool Advancing = Animation.Playing && std::isfinite(Item.EffectiveDeltaSec) && Item.EffectiveDeltaSec > 0.0f;
    return LocomotionFrameInfo{
        .EntityWorldPosition = Item.EntityWorldPosition,
        .EntityWorldRotation = Item.EntityWorldRotation,
        .EntityWorldScale = Item.EntityWorldScale,
        .DeltaSec = Advancing ? Item.EffectiveDeltaSec : 0.0f,
        .Grounded = Item.Carried->ActiveState == LocomotionAnimationState::Grounded &&
            Animation.LocomotionState == LocomotionAnimationState::Grounded && !Item.ExternalDrive,
        .UsesClipContacts = Item.Carried->TurnAround.Active,
        .ClipContacts = Item.TurnAroundContacts,
    };
}

// Lean (local pose only): runs before the model matrices of foot placement are built.
void ApplyLocomotionLeanStep(EvaluationWorkItem& Item, core::Vec3& OutVelocityMps) {
    AnimationRuntimeComponent& Run = *Item.Carried;
    const LocomotionFrameInfo Frame = MakeLocomotionFrame(Item);
    core::Vec3 AccelerationMps2{0.0f};
    TrackLocomotionVelocity(Frame, Run.Locomotion, OutVelocityMps, AccelerationMps2);
    if (Item.Lean != nullptr && Item.Lean->Enabled) {
        ApplyLocomotionLean(
            *Item.Skeleton,
            ToLocomotionJoints(Item.State->Joints),
            *Item.Lean,
            Frame,
            OutVelocityMps,
            AccelerationMps2,
            Run.Locomotion,
            Run.LocalPoses
        );
    } else {
        Run.Locomotion.LeanRad = core::Vec2{0.0f, 0.0f};
        Run.Locomotion.ClimbVelocityMps = core::Vec3{0.0f};
        Run.Locomotion.LeanVelocityPerSec = core::Vec2{0.0f, 0.0f};
    }
}

// Stride warping: needs this tick's model matrices, runs before foot placement IK.
void ApplyStrideWarpingStep(EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    AnimationRuntimeComponent& Run = *Item.Carried;
    if (Item.StrideWarping == nullptr || !Item.StrideWarping->Enabled) {
        Run.Locomotion.StrideRatio = 1.0f;
        return;
    }
    core::Vec2 ClipDirection = Item.ClipDirection;
    if (ClipDirection == core::Vec2{0.0f, 0.0f}) {
        const core::Vec3 Travel = glm::inverse(Item.EntityWorldRotation) * VelocityMps;
        const f32 SpeedMps = std::hypot(Travel.x, Travel.z);
        ClipDirection = SpeedMps > 1e-4f ? core::Vec2{Travel.x, Travel.z} / SpeedMps : core::Vec2{0.0f, 1.0f};
    }
    ApplyStrideWarping(
        *Item.Skeleton,
        ToLocomotionJoints(Item.State->Joints),
        *Item.StrideWarping,
        MakeLocomotionFrame(Item),
        VelocityMps,
        ClipDirection * Item.ClipSpeedMps,
        Run.Locomotion,
        Run.LocalPoses,
        Run.ModelSpaceMatrices,
        Item.State->SkinningMatrices,
        WorkerScratch.VisitState
    );
}

// Foot locking: after foot placement IK, so a pinned foot keeps this tick's ground height.
void ApplyFootLockStep(EvaluationWorkItem& Item) {
    AnimationRuntimeComponent& Run = *Item.Carried;
    if (Item.FootLock == nullptr || !Item.FootLock->Enabled) {
        Run.Locomotion.LeftFoot = FootLockFootState{};
        Run.Locomotion.RightFoot = FootLockFootState{};
        return;
    }
    ApplyFootLock(
        *Item.Skeleton,
        ToLocomotionJoints(Item.State->Joints),
        *Item.FootLock,
        MakeLocomotionFrame(Item),
        Run.Locomotion,
        Run.LocalPoses,
        Run.ModelSpaceMatrices,
        Item.State->SkinningMatrices,
        WorkerScratch.VisitState
    );
}

// One leg of the foot placement: which joints, and the ground the runtime probed under the foot.
struct FootPlacementLeg {
    i32 Thigh = -1;
    i32 Calf = -1;
    i32 Foot = -1;
    core::Vec3 TargetModel{0.0f};
    core::Vec3 NormalModel{0.0f, 1.0f, 0.0f};
    f32 OutwardSign = 1.0f;
};

std::array<FootPlacementLeg, 2> FootPlacementLegs(const EvaluationWorkItem& Item) {
    const CachedHumanoidJoints& Joints = Item.State->Joints;
    const FootPlacementComponent& Foot = *Item.FootComponent;
    const std::array<f32, 2>& GroundM = Item.Carried->Locomotion.FootGroundM;
    return {{
        {.Thigh = Joints.LeftThigh,
         .Calf = Joints.LeftCalf,
         .Foot = Joints.LeftFoot,
         .TargetModel = {Foot.LeftFootTargetModel.x, GroundM[0], Foot.LeftFootTargetModel.z},
         .NormalModel = Foot.LeftFootNormalModel,
         .OutwardSign = 1.0f},
        {.Thigh = Joints.RightThigh,
         .Calf = Joints.RightCalf,
         .Foot = Joints.RightFoot,
         .TargetModel = {Foot.RightFootTargetModel.x, GroundM[1], Foot.RightFootTargetModel.z},
         .NormalModel = Foot.RightFootNormalModel,
         .OutwardSign = -1.0f},
    }};
}

bool HasFootPlacement(const EvaluationWorkItem& Item) {
    return Item.FootComponent != nullptr && Item.FootComponent->Active && Item.FootComponent->Weight > 1e-3f;
}

// Follows the probed ground under each foot. The probe steps at a stair edge; the shown foot rises over a few ticks.
void TrackFootGround(EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    constexpr f32 HalfLifeSec = 0.025f;
    LocomotionAdjustmentState& State = Item.Carried->Locomotion;
    if (!HasFootPlacement(Item)) {
        State.HasFootGround = false;
        return;
    }
    const std::array<f32, 2> TargetM{
        Item.FootComponent->LeftFootTargetModel.y,
        Item.FootComponent->RightFootTargetModel.y,
    };
    const f32 DeltaSec = MakeLocomotionFrame(Item).DeltaSec;
    const f32 RiseM = VelocityMps.y * DeltaSec / std::max(0.01f, std::abs(Item.EntityWorldScale.y));
    for (usize Foot = 0; Foot < TargetM.size(); ++Foot) {
        if (!State.HasFootGround) {
            State.FootGroundM[Foot] = TargetM[Foot];
        } else if (DeltaSec > 0.0f) {
            const f32 ShownM = State.FootGroundM[Foot] - RiseM;
            State.FootGroundM[Foot] = std::lerp(TargetM[Foot], ShownM, std::exp2(-DeltaSec / HalfLifeSec));
        }
    }
    State.HasFootGround = true;
}

// How far the hips have to sink (<= 0) so both legs reach the ground under their feet without overstretching. A foot
// left behind while walking does not hold the hips down: it pushes off and leaves the ground.
f32 PelvisReachOffsetM(const EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    constexpr f32 StraightLeg = 0.975f;
    const std::vector<core::Mat4>& Model = Item.Carried->ModelSpaceMatrices;
    const f32 SoleM = std::max(0.0f, Item.FootComponent->SoleHeightM);
    const core::Vec3 Travel = glm::inverse(Item.EntityWorldRotation) * VelocityMps;
    const f32 SpeedMps = std::hypot(Travel.x, Travel.z);
    f32 OffsetM = 0.0f;
    for (const FootPlacementLeg& Leg : FootPlacementLegs(Item)) {
        if (Leg.Thigh < 0 || Leg.Calf < 0 || Leg.Foot < 0 || std::cmp_greater_equal(Leg.Foot, Model.size())) {
            continue;
        }
        const core::Vec3 Thigh{Model[static_cast<usize>(Leg.Thigh)][3]};
        const core::Vec3 Calf{Model[static_cast<usize>(Leg.Calf)][3]};
        const core::Vec3 Foot{Model[static_cast<usize>(Leg.Foot)][3]};
        const f32 LengthM = glm::distance(Thigh, Calf) + glm::distance(Calf, Foot);
        const f32 ReachM = std::max(LengthM * StraightLeg, glm::distance(Thigh, Foot));
        const f32 PlanarM = std::hypot(Foot.x - Thigh.x, Foot.z - Thigh.z);
        const f32 AnkleM = Leg.TargetModel.y + std::max(0.0f, Foot.y - SoleM);
        const f32 HighestThighM = AnkleM + std::sqrt(std::max(0.0f, ReachM * ReachM - PlanarM * PlanarM));
        const f32 BehindM = ((Thigh.x - Foot.x) * Travel.x + (Thigh.z - Foot.z) * Travel.z) / std::max(SpeedMps, 1e-3f);
        const f32 PushesOff = glm::smoothstep(0.0f, 0.25f, BehindM) * glm::smoothstep(0.2f, 1.0f, SpeedMps);
        OffsetM = std::min(OffsetM, (HighestThighM - Thigh.y) * (1.0f - PushesOff));
    }
    return OffsetM;
}

// Height the hips move by to follow uneven ground. The difference to the lowest ground is the limit, the reach of the
// legs decides, and the hips follow in the world: neither a stair edge nor the capsule's own steps make them jump.
f32 PelvisGroundOffsetM(EvaluationWorkItem& Item, const core::Vec3& VelocityMps) {
    constexpr f32 HalfLifeSec = 0.06f;
    const FootPlacementComponent* Foot = Item.FootComponent;
    AnimationRuntimeComponent& Run = *Item.Carried;
    if (Foot == nullptr || !std::isfinite(Foot->PelvisHeightOffsetM)) {
        Run.Locomotion.PelvisOffsetM = 0.0f;
        Run.Locomotion.PelvisReachM = 0.0f;
        return 0.0f;
    }
    const f32 LowestM = -(std::max(0.0f, Foot->MaxPelvisDropM) + 0.17f);
    const f32 HighestM = std::max(0.0f, Foot->MaxPelvisRaiseM);
    f32 OffsetM = std::clamp(Foot->PelvisHeightOffsetM, LowestM, HighestM);
    if (!HasFootPlacement(Item)) {
        Run.Locomotion.PelvisOffsetM = OffsetM;
        Run.Locomotion.PelvisReachM = OffsetM;
        return OffsetM;
    }
    if (OffsetM < -1e-4f) {
        // The reach is measured on this tick's clip pose.
        ComputeModelAndSkinningMatrices(
            *Item.Skeleton,
            Run.LocalPoses,
            Run.ModelSpaceMatrices,
            Item.State->SkinningMatrices,
            WorkerScratch.VisitState
        );
        OffsetM = std::max(OffsetM, PelvisReachOffsetM(Item, VelocityMps));
    }
    const f32 DeltaSec = MakeLocomotionFrame(Item).DeltaSec;
    if (DeltaSec > 0.0f) {
        // The knee of the standing leg stays a little bent, so the hips rise less between the steps down a slope.
        constexpr f32 RiseHalfLifeSec = 0.12f;
        const f32 Held = std::exp2(-DeltaSec / RiseHalfLifeSec);
        OffsetM = std::min(OffsetM, std::lerp(OffsetM, Run.Locomotion.PelvisReachM, Held));
        Run.Locomotion.PelvisReachM = OffsetM;
        const f32 RiseM = VelocityMps.y * DeltaSec / std::max(0.01f, std::abs(Item.EntityWorldScale.y));
        const f32 ShownM = Run.Locomotion.PelvisOffsetM - RiseM;
        Run.Locomotion.PelvisOffsetM =
            std::clamp(std::lerp(OffsetM, ShownM, std::exp2(-DeltaSec / HalfLifeSec)), LowestM, HighestM);
    }
    return Run.Locomotion.PelvisOffsetM;
}

// Puts one foot on its ground, keeping the clip's swing lift and bending the knee outward.
void PlaceFoot(EvaluationWorkItem& Item, const FootPlacementLeg& Leg, f32 PelvisOffsetM) {
    AnimationRuntimeComponent& Run = *Item.Carried;
    const FootPlacementComponent& Foot = *Item.FootComponent;
    if (Leg.Thigh < 0 || Leg.Calf < 0 || Leg.Foot < 0) {
        return;
    }
    core::Vec3 TargetPosition = Leg.TargetModel;
    if (std::cmp_less(Leg.Foot, Run.ModelSpaceMatrices.size())) {
        // The probe only decides the height: the planar position follows this tick's animated foot (the probed one is
        // last tick's shown foot, and chasing it drags the foot behind the clip).
        const core::Vec4& AnimatedFoot = Run.ModelSpaceMatrices[static_cast<usize>(Leg.Foot)][3];
        const f32 ClipSwingLift = std::max(0.0f, AnimatedFoot.y - PelvisOffsetM - std::max(0.0f, Foot.SoleHeightM));
        TargetPosition = {AnimatedFoot.x, TargetPosition.y + ClipSwingLift, AnimatedFoot.z};
    }
    const f32 SwivelRad = core::ToRadians(Foot.KneeSwivelAngleDeg).Value;
    // A false return only means a limb joint is missing; the animated pose is then kept as is.
    (void)SolveTwoBoneIk(
        *Item.Skeleton,
        Run.LocalPoses,
        Run.ModelSpaceMatrices,
        Item.State->SkinningMatrices,
        TwoBoneIkTarget{
            .Enabled = true,
            .RootJointIndex = Leg.Thigh,
            .MidJointIndex = Leg.Calf,
            .EndJointIndex = Leg.Foot,
            .TargetModelPosition = TargetPosition,
            .PoleVectorModelDirection = core::Vec3{std::sin(SwivelRad) * Leg.OutwardSign, 0.0f, std::cos(SwivelRad)},
            .Weight = Foot.Weight,
            .AlignEndNormal = true,
            .TargetEndModelNormal = Leg.NormalModel,
        },
        &WorkerScratch.VisitState
    );
}

void ApplyPelvisAndFootIk(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    EntityAnimationRuntimeState& State = *Item.State;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;

    // Foot placement targets come from FootPlacementComponent telemetry, written by the runtime ground probe
    // (which also fades them out when the component is disabled, so they are applied regardless of Enabled).
    core::Vec3 VelocityMps{0.0f};
    ApplyLocomotionLeanStep(Item, VelocityMps);
    TrackFootGround(Item, VelocityMps);

    const f32 PelvisOffsetM = PelvisGroundOffsetM(Item, VelocityMps);
    if (std::abs(PelvisOffsetM) > 1e-4f && State.Joints.Hips >= 0 &&
        std::cmp_less(State.Joints.Hips, Run.LocalPoses.size())) {
        const auto HipsU = static_cast<usize>(State.Joints.Hips);
        Run.LocalPoses[HipsU].Translation +=
            ModelDeltaToJointLocalDelta(Skeleton, HipsU, Run.LocalPoses, core::Vec3{0.0f, PelvisOffsetM, 0.0f});
    }

    ComputeModelAndSkinningMatrices(
        Skeleton,
        Run.LocalPoses,
        Run.ModelSpaceMatrices,
        State.SkinningMatrices,
        Scratch.VisitState
    );
    if (Item.Crouch != nullptr && Item.Crouch->Enabled) {
        ApplyCrouchPose(
            Skeleton,
            ToLocomotionJoints(State.Joints),
            *Item.Crouch,
            MakeLocomotionFrame(Item),
            Run.Locomotion,
            Run.LocalPoses,
            Run.ModelSpaceMatrices,
            State.SkinningMatrices,
            Scratch.VisitState
        );
    }
    if (Item.Landing != nullptr && Item.Landing->Enabled) {
        ApplyLandingAbsorption(
            Skeleton,
            ToLocomotionJoints(State.Joints),
            *Item.Landing,
            MakeLocomotionFrame(Item),
            VelocityMps,
            Run.Locomotion,
            Run.LocalPoses,
            Run.ModelSpaceMatrices,
            State.SkinningMatrices,
            Scratch.VisitState
        );
    }
    ApplyStrideWarpingStep(Item, VelocityMps);

    // Foot Placement IK (with outward knee pole swivel + ankle ground normal alignment,
    // preserving authored clip swing-foot lift above sole height during locomotion).
    if (HasFootPlacement(Item)) {
        for (const FootPlacementLeg& Leg : FootPlacementLegs(Item)) {
            PlaceFoot(Item, Leg, PelvisOffsetM);
        }
    }
    ApplyFootLockStep(Item);
}

// Look-At IK (LookAtIkComponent) and generic 2-bone hand IK (HandIkComponent).
void ApplyLookAtAndHandIk(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    EntityAnimationRuntimeState& State = *Item.State;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;

    if (const LookAtIkComponent* LookAt = Item.LookAtComponent;
        LookAt != nullptr && LookAt->Enabled && LookAt->Weight > 1e-3f && State.Joints.Head >= 0) {
        const core::DVec3 WorldDelta = LookAt->TargetWorld.OffsetFrom(Item.EntityWorldPosition);
        const core::Vec3 RelativeWorld{
            static_cast<f32>(WorldDelta.x),
            static_cast<f32>(WorldDelta.y),
            static_cast<f32>(WorldDelta.z)
        };
        const core::Vec3 InverseScale{
            (std::abs(Item.EntityWorldScale.x) > 1e-4f) ? (1.0f / Item.EntityWorldScale.x) : 1.0f,
            (std::abs(Item.EntityWorldScale.y) > 1e-4f) ? (1.0f / Item.EntityWorldScale.y) : 1.0f,
            (std::abs(Item.EntityWorldScale.z) > 1e-4f) ? (1.0f / Item.EntityWorldScale.z) : 1.0f,
        };
        const core::Vec3 TargetModel = (glm::inverse(Item.EntityWorldRotation) * RelativeWorld) * InverseScale;

        (void)SolveLookAtIk(
            Skeleton,
            Run.LocalPoses,
            Run.ModelSpaceMatrices,
            State.SkinningMatrices,
            LookAtIkTarget{
                .Enabled = true,
                .UpperChestJointIndex = State.Joints.UpperChest,
                .NeckJointIndex = State.Joints.Neck,
                .HeadJointIndex = State.Joints.Head,
                .LeftEyeJointIndex = State.Joints.LeftEye,
                .RightEyeJointIndex = State.Joints.RightEye,
                .TargetModelPosition = TargetModel,
                .Weight = LookAt->Weight,
                .MaxYawRad = core::ToRadians(LookAt->MaxYawDeg).Value,
                .MaxPitchRad = core::ToRadians(LookAt->MaxPitchDeg).Value,
                .HasHeadTPoseModelRotation = State.Joints.HasHeadTPose,
                .HeadTPoseModelRotation = State.Joints.HeadTPoseModelRotation,
            },
            &Scratch.VisitState
        );
    }

    if (const HandIkComponent* Hand = Item.HandComponent; Hand != nullptr && Hand->Enabled && Hand->Weight > 1e-3f) {
        const f32 LPoleLength = glm::length(Hand->LeftPoleModel);
        const core::Vec3 LPoleUnit = (LPoleLength > 1e-4f) ? (Hand->LeftPoleModel / LPoleLength)
                                                           : glm::normalize(core::Vec3{0.45f, -0.80f, -0.38f});
        const f32 RPoleLength = glm::length(Hand->RightPoleModel);
        const core::Vec3 RPoleUnit = (RPoleLength > 1e-4f) ? (Hand->RightPoleModel / RPoleLength)
                                                           : glm::normalize(core::Vec3{-0.45f, -0.80f, -0.38f});

        if (State.Joints.LeftUpperArm >= 0 && State.Joints.LeftLowerArm >= 0 && State.Joints.LeftHand >= 0) {
            (void)SolveTwoBoneIk(
                Skeleton,
                Run.LocalPoses,
                Run.ModelSpaceMatrices,
                State.SkinningMatrices,
                TwoBoneIkTarget{
                    .Enabled = true,
                    .RootJointIndex = State.Joints.LeftUpperArm,
                    .MidJointIndex = State.Joints.LeftLowerArm,
                    .EndJointIndex = State.Joints.LeftHand,
                    .TargetModelPosition = Hand->LeftTargetModel,
                    .PoleVectorModelDirection = LPoleUnit,
                    .Weight = Hand->Weight,
                },
                &Scratch.VisitState
            );
        }
        if (State.Joints.RightUpperArm >= 0 && State.Joints.RightLowerArm >= 0 && State.Joints.RightHand >= 0) {
            (void)SolveTwoBoneIk(
                Skeleton,
                Run.LocalPoses,
                Run.ModelSpaceMatrices,
                State.SkinningMatrices,
                TwoBoneIkTarget{
                    .Enabled = true,
                    .RootJointIndex = State.Joints.RightUpperArm,
                    .MidJointIndex = State.Joints.RightLowerArm,
                    .EndJointIndex = State.Joints.RightHand,
                    .TargetModelPosition = Hand->RightTargetModel,
                    .PoleVectorModelDirection = RPoleUnit,
                    .Weight = Hand->Weight,
                },
                &Scratch.VisitState
            );
        }
    }
}

// Samples the base pose for the active state, then root motion, state crossfade, upper-body layer, MMD rig and IK.
// Blends a LocomotionState change: Inertialization fades the offset from the pose last shown (FrozenTransitionPose)
// to the new state's pose; Crossfade blends from FrozenTransitionPose over StateBlendDuration.
void BlendStateTransition(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const AnimatorComponent& Animation = *Item.Animator;

    if (Animation.TransitionMode == AnimationTransitionMode::Inertialization) {
        if (Run.PendingInertialization) {
            BeginPoseInertialization(
                Run.FrozenTransitionPose,
                Run.PreviousLocalPoses,
                Run.LocalPoses,
                SafeDeltaSec,
                Run.Inertialization
            );
            Run.PreviousLocalPoses = Run.FrozenTransitionPose;
            Run.PendingInertialization = false;
        }
        const f32 HalfLifeSec = (Run.TurnAround.OwnsTransition && Item.GraphProfile != nullptr)
            ? Item.GraphProfile->TurnAround.BlendHalfLifeSec
            : Animation.TransitionHalfLifeSec;
        StepPoseInertialization(Run.Inertialization, std::max(0.0f, HalfLifeSec), SafeDeltaSec);
        ApplyPoseInertialization(Run.Inertialization, Run.LocalPoses);
        return;
    }

    Run.PendingInertialization = false;
    Run.Inertialization.Active = false;
    const f32 BlendDuration = std::max(0.0f, Animation.StateBlendDuration);
    if (!Run.FrozenTransitionPose.empty() && Run.FrozenTransitionPose.size() == Run.LocalPoses.size() &&
        BlendDuration > 1e-4f && Run.StateTransitionElapsed < BlendDuration) {
        const f32 CrossAlpha = std::clamp(Run.StateTransitionElapsed / BlendDuration, 0.0f, 1.0f);
        BlendLocalPoses(Run.FrozenTransitionPose, Run.LocalPoses, CrossAlpha, Scratch.PoseD);
        Run.LocalPoses.swap(Scratch.PoseD);
    }
}

void EvaluateAnimatedPose(
    EvaluationWorkItem& Item,
    f32 SafeDeltaSec,
    f32 PreviousGlobalTime,
    f32 PreviousNormalizedPhase
) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    EntityAnimationRuntimeState& State = *Item.State;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    AnimatorComponent& Animation = *Item.Animator;

    bool ExtractRootThisTick = Animation.EnableRootMotion;
    ResolvedClipRef RootMotionClipRef{};
    f32 RootPreviousEvaluationTime = PreviousGlobalTime;
    f32 RootCurrentEvaluationTime = Animation.CurrentTimeSec;
    bool RootLooping = Animation.Looping;
    bool CheckStateOnFinish = false;

    State.LastBlendWeights2D.clear();
    State.LastBlendClips2D.clear();
    State.LastActiveClipPath.clear();

    MmdIkEnabledScratch.clear();
    if (Animation.Mode == AnimationPlaybackMode::SingleClip) {
        // VMD IK on / off keys of a clip cooked for this skeleton (not retargeted).
        if (!Skeleton.MmdRig.IkChains.empty() && Item.SingleClip.Clip && !Item.SingleClip.RigPair) {
            const asset::AnimationAssetData& Clip = *Item.SingleClip.Clip;
            const f32 IkTime = ResolveClipTime(Clip, Animation.CurrentTimeSec, Animation.Looping);
            SampleMmdIkEnabled(Skeleton.MmdRig, Clip, IkTime, MmdIkEnabledScratch);
        }
        SampleResolvedClip(
            Skeleton,
            Item.SingleClip,
            Animation.CurrentTimeSec,
            Animation.Looping,
            Run.LocalPoses,
            Scratch,
            &Scratch.ClipMorphScratch
        );
        RootMotionClipRef = Item.SingleClip;
        if (Item.SingleClip.Clip) {
            State.LastActiveClipPath = Item.SingleClip.Clip->LogicalPath;
        }
    } else if (Animation.Mode == AnimationPlaybackMode::AnimationGraph && Item.GraphProfile != nullptr) {
        SampleAnimationGraphPose(
            Item,
            SafeDeltaSec,
            PreviousNormalizedPhase,
            ExtractRootThisTick,
            RootMotionClipRef,
            RootPreviousEvaluationTime,
            RootCurrentEvaluationTime,
            RootLooping,
            CheckStateOnFinish
        );
    } else {
        SampleLocomotionBlendPose(
            Item,
            SafeDeltaSec,
            ExtractRootThisTick,
            RootMotionClipRef,
            RootPreviousEvaluationTime,
            RootCurrentEvaluationTime,
            RootLooping,
            CheckStateOnFinish
        );
    }

    // Extract Root Motion translation + yaw deltas on Hips & lock horizontal offset out of visual pose!
    if (ExtractRootThisTick && RootMotionClipRef.Clip) {
        ExtractRootMotion(
            Item,
            SafeDeltaSec,
            RootMotionClipRef,
            RootPreviousEvaluationTime,
            RootCurrentEvaluationTime,
            RootLooping
        );
    }

    // Transition out of non-looping AnimationGraph states (e.g. Rolling -> Grounded) when clip finishes.
    if (CheckStateOnFinish && Item.ActiveStateClip.Clip && SafeDeltaSec > 0.0f) {
        const f32 ClipDuration = std::max(0.0f, Item.ActiveStateClip.Clip->DurationSec);
        if (ClipDuration > 1e-4f && Run.StateLocalTimeSec >= ClipDuration) {
            const std::string FinishedName =
                (Run.ActiveState == LocomotionAnimationState::CustomState && !Run.ActiveCustomStateName.empty())
                ? Run.ActiveCustomStateName
                : std::string(LocomotionAnimationStateToKey(Run.ActiveState));
            State.LocalNotifies.push_back(
                AnimationNotifyEvent{
                    .Entity = Item.Entity,
                    .EventName = "StateFinished:" + FinishedName,
                    .NormalizedPhase = 1.0f,
                    .LocomotionSpeedMps = Animation.LocomotionSpeedMps,
                }
            );
            if (Item.ActiveStateOnFinish == "Grounded") {
                Animation.LocomotionState = LocomotionAnimationState::Grounded;
                Animation.CustomStateName.clear();
            } else if (Item.ActiveStateOnFinish == "Jumping") {
                Animation.LocomotionState = LocomotionAnimationState::Jumping;
                Animation.CustomStateName.clear();
            } else {
                Animation.LocomotionState = LocomotionAnimationState::CustomState;
                Animation.CustomStateName = Item.ActiveStateOnFinish;
            }
        }
    }

    BlendStateTransition(Item, SafeDeltaSec);
    Run.BasePoses = Run.LocalPoses;

    ApplyUpperBodyLayer(Item, SafeDeltaSec);

    // MMD append bones and IK (PMX-converted skeletons only), in the rig's deform order.
    if (!Skeleton.MmdRig.IsEmpty()) {
        SolveMmdRig(Skeleton, MmdIkEnabledScratch, Run.LocalPoses, MmdWorkerScratch, &State.MmdStats);
    }

    ApplyPelvisAndFootIk(Item);

    ApplyLookAtAndHandIk(Item);
}

// Advances the animator clock, tracks locomotion state changes (snapshotting the pose for the crossfade) and
// evaluates the pose; a settled ragdoll state only refreshes the matrices.
void EvaluateAnimatorPose(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    EntityAnimationRuntimeState& State = *Item.State;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    AnimatorComponent& Animation = *Item.Animator;
    const f32 DeltaSec = Item.EffectiveDeltaSec;

    if (!std::isfinite(Animation.CurrentTimeSec)) {
        Animation.CurrentTimeSec = 0.0f;
    }
    if (!std::isfinite(Animation.NormalizedPhase)) {
        Animation.NormalizedPhase = 0.0f;
    }
    if (!std::isfinite(Animation.UpperBodyTimeSec)) {
        Animation.UpperBodyTimeSec = 0.0f;
    }

    const f32 SafeSpeed = std::isfinite(Animation.PlaybackSpeed) ? Animation.PlaybackSpeed : 1.0f;
    const f32 SafeDeltaSec =
        (Animation.Playing && std::isfinite(DeltaSec) && DeltaSec > 0.0f) ? (DeltaSec * SafeSpeed) : 0.0f;
    const f32 PreviousGlobalTime = Animation.CurrentTimeSec;
    Animation.CurrentTimeSec += SafeDeltaSec;
    if (std::abs(Animation.CurrentTimeSec) > 86400.0f) {
        Animation.CurrentTimeSec = std::fmod(Animation.CurrentTimeSec, 3600.0f);
    }

    Animation.NormalizedPhase = std::fmod(Animation.NormalizedPhase, 1.0f);
    if (Animation.NormalizedPhase < 0.0f) {
        Animation.NormalizedPhase += 1.0f;
    }
    const f32 PreviousNormalizedPhase = Animation.NormalizedPhase;

    // Snapshot current pose whenever LocomotionState changes (prevents 3-way crossfade snaps
    // and seamlessly blends out of settled Ragdoll into GetUpFront/GetUpBack!).
    if (!Run.StateInitialized) {
        Run.ActiveState = Animation.LocomotionState;
        Run.ActiveCustomStateName = (Animation.LocomotionState == LocomotionAnimationState::CustomState)
            ? Animation.CustomStateName
            : std::string{};
        Run.StateTransitionElapsed = 10.0f;
        Run.StateLocalTimeSec = 0.0f;
        Run.StateInitialized = true;
        Run.HasPreviousRootSample = false;
    } else if (
        Animation.LocomotionState != Run.ActiveState ||
        (Animation.LocomotionState == LocomotionAnimationState::CustomState &&
         Animation.CustomStateName != Run.ActiveCustomStateName)
    ) {
        Run.FrozenTransitionPose = Run.TransitionSourcePose();
        Run.PendingInertialization = !Run.LocalPoses.empty();
        const bool Landed = Run.ActiveState == LocomotionAnimationState::Jumping &&
            Animation.LocomotionState == LocomotionAnimationState::Grounded;
        if (Landed && Run.StateMovingClip >= 0 && Run.PreviousLocalPoses.size() == Skeleton.Joints.size()) {
            MatchPhaseToShownPose(Item, SafeDeltaSec);
        }
        const f32 StartSec = StateStartSec(Item);
        Run.StateMovingClip = ChooseMovingStateClip(Item, StartSec, SafeDeltaSec);
        Run.ActiveState = Animation.LocomotionState;
        Run.ActiveCustomStateName = (Animation.LocomotionState == LocomotionAnimationState::CustomState)
            ? Animation.CustomStateName
            : std::string{};
        Run.StateTransitionElapsed = 0.0f;
        Run.StateLocalTimeSec = StartSec;
        Run.HasPreviousRootSample = false;
    } else if (Animation.Playing && DeltaSec > 0.0f) {
        Run.StateTransitionElapsed += DeltaSec;
        Run.StateLocalTimeSec += SafeDeltaSec;
    }
    if (Run.StateMovingClip >= 0 && std::cmp_less(Run.StateMovingClip, Item.MovingStateClips.size())) {
        Item.ActiveStateClip = Item.MovingStateClips[static_cast<usize>(Run.StateMovingClip)];
    }
    if (Run.ActiveState == LocomotionAnimationState::Ragdoll) {
        // Physics drives the pose: nothing to fade into; the get-up transition starts from the ragdoll pose.
        Run.PendingInertialization = false;
        Run.Inertialization.Active = false;
        ResetLocomotionAdjustment(Run.Locomotion);
        Run.MotionMatching = MotionMatchingState{};
    }
    UpdateTurnAround(Item, SafeDeltaSec);
    // History for the source velocity of the next transition (kept as is on the transition tick itself, where
    // BlendStateTransition still needs the pose before FrozenTransitionPose).
    if (SafeDeltaSec > 0.0f && !Run.PendingInertialization) {
        Run.PreviousLocalPoses = Run.TransitionSourcePose();
    }

    if (Run.ActiveState == LocomotionAnimationState::Ragdoll) {
        if (Run.LocalPoses.size() != Skeleton.Joints.size()) {
            InitializeBindPose(Skeleton, Run.LocalPoses);
        }
        ComputeModelAndSkinningMatrices(
            Skeleton,
            Run.LocalPoses,
            Run.ModelSpaceMatrices,
            State.SkinningMatrices,
            Scratch.VisitState
        );
    } else {
        EvaluateAnimatedPose(Item, SafeDeltaSec, PreviousGlobalTime, PreviousNormalizedPhase);
    }
}

// SpringBone secondary physics: after animgraph / IK pose evaluation, before the palette is consumed.
void StepItemSpringBones(EvaluationWorkItem& Item, bool HoldRagdollPose) {
    EntityAnimationRuntimeState& State = *Item.State;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const f32 DeltaSec = Item.EffectiveDeltaSec;

    if (Item.SpringComponent != nullptr && Item.SpringTuning != nullptr) {
        const bool RagdollActive =
            HoldRagdollPose || (Item.Animator != nullptr && Run.ActiveState == LocomotionAnimationState::Ragdoll);
        if (RagdollActive) {
            ResetSpringBoneSimulation(Run.SpringSim);
        } else {
            const SpringBoneComponent& Spring = *Item.SpringComponent;
            const auto SafeScale = [](f32 Value) noexcept {
                return std::isfinite(Value) ? Value : 1.0f;
            };
            StepSpringBones(
                Skeleton,
                *Item.SpringTuning,
                SpringBoneStepInput{
                    .DeltaSec = DeltaSec,
                    .TickSec = Item.TickDeltaSec,
                    .SimTimeSec = Item.SpringSimTimeSec,
                    .EntityWorldPosition = Item.EntityWorldPosition,
                    .EntityWorldRotation = Item.EntityWorldRotation,
                    .EntityUniformScale = Item.EntityWorldScale.y,
                    .WindScale = SafeScale(Spring.WindScale),
                    .StiffnessScale = std::max(0.0f, SafeScale(Spring.StiffnessScale)),
                    .GravityScale = SafeScale(Spring.GravityScale),
                    .DragScale = std::max(0.0f, SafeScale(Spring.DragScale)),
                    .AnchorInertiaScale = std::max(0.0f, SafeScale(Spring.AnchorInertiaScale)),
                },
                Run.LocalPoses,
                Run.ModelSpaceMatrices,
                State.SkinningMatrices,
                State.SpringRig,
                Run.SpringSim
            );
        }
    }
}

// Merges animated MorphWeights channels with ExpressionComponent preset weights (and auto-blink).
void EvaluateMorphsAndExpressions(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    EntityAnimationRuntimeState& State = *Item.State;
    const f32 DeltaSec = Item.EffectiveDeltaSec;

    for (const ActiveMorphWeightEntry& ClipMorph : Scratch.ClipMorphScratch) {
        AccumulateMorphWeight(
            State.ActiveMorphWeights,
            ClipMorph.MeshLogicalPath,
            ClipMorph.MorphTargetName,
            ClipMorph.MorphTargetIndex,
            ClipMorph.Weight
        );
    }

    if (Item.Expression != nullptr) {
        ExpressionComponent& Expression = *Item.Expression;
        f32 AutoBlinkWeight = 0.0f;
        if (Expression.AutoBlinkEnabled && !Item.ExternalDrive) {
            const f32 Interval = std::max(0.4f, Expression.BlinkIntervalSec);
            const f32 Duration = std::clamp(Expression.BlinkDurationSec, 0.04f, Interval * 0.5f);
            if ((Item.Animator == nullptr || Item.Animator->Playing) && DeltaSec > 0.0f) {
                Expression.BlinkTimerSec = std::fmod(Expression.BlinkTimerSec + DeltaSec, Interval);
            }
            if (Expression.BlinkTimerSec < Duration) {
                const f32 BlinkPhase = Expression.BlinkTimerSec / Duration;
                AutoBlinkWeight = std::sin(BlinkPhase * glm::pi<f32>());
            }
        }

        const f32 FinalBlink = std::clamp(std::max(Expression.Blink, AutoBlinkWeight), 0.0f, 1.0f);
        struct PresetSample {
            asset::ExpressionPresetId Id;
            const char* FallbackMorphName;
            f32 Weight;
        };
        const std::array<PresetSample, 11> PresetInputs = {{
            {.Id = asset::ExpressionPresetId::Happy, .FallbackMorphName = "Happy", .Weight = Expression.Happy},
            {.Id = asset::ExpressionPresetId::Angry, .FallbackMorphName = "Angry", .Weight = Expression.Angry},
            {.Id = asset::ExpressionPresetId::Sad, .FallbackMorphName = "Sad", .Weight = Expression.Sad},
            {.Id = asset::ExpressionPresetId::Relaxed, .FallbackMorphName = "Relaxed", .Weight = Expression.Relaxed},
            {.Id = asset::ExpressionPresetId::Surprised,
             .FallbackMorphName = "Surprised",
             .Weight = Expression.Surprised},
            {.Id = asset::ExpressionPresetId::Blink, .FallbackMorphName = "Blink", .Weight = FinalBlink},
            {.Id = asset::ExpressionPresetId::Aa, .FallbackMorphName = "Aa", .Weight = Expression.Aa},
            {.Id = asset::ExpressionPresetId::Ih, .FallbackMorphName = "Ih", .Weight = Expression.Ih},
            {.Id = asset::ExpressionPresetId::Ou, .FallbackMorphName = "Ou", .Weight = Expression.Ou},
            {.Id = asset::ExpressionPresetId::Ee, .FallbackMorphName = "Ee", .Weight = Expression.Ee},
            {.Id = asset::ExpressionPresetId::Oh, .FallbackMorphName = "Oh", .Weight = Expression.Oh},
        }};

        for (const PresetSample& Sample : PresetInputs) {
            if (!std::isfinite(Sample.Weight) || Sample.Weight <= 1e-4f) {
                continue;
            }
            const f32 ClampedValue = std::clamp(Sample.Weight, 0.0f, 1.0f);
            const asset::ExpressionBindingDescription* Binding =
                State.Avatar ? State.Avatar->FindExpressionPreset(Sample.Id) : nullptr;
            if (Binding != nullptr && !Binding->MorphBinds.empty()) {
                const f32 EffectiveW = Binding->IsBinary ? ((ClampedValue >= 0.5f) ? 1.0f : 0.0f) : ClampedValue;
                if (EffectiveW <= 1e-4f) {
                    continue;
                }
                for (const asset::MorphTargetBindDescription& Bind : Binding->MorphBinds) {
                    AccumulateMorphWeight(
                        State.ActiveMorphWeights,
                        Bind.MeshLogicalPath,
                        Bind.MorphTargetName,
                        Bind.MorphTargetIndex,
                        EffectiveW * Bind.WeightScale
                    );
                }
            } else {
                // Direct morph-name fallback when mesh lacks explicit VRM expression bindings.
                AccumulateMorphWeight(State.ActiveMorphWeights, {}, Sample.FallbackMorphName, -1, ClampedValue);
            }
        }
    }
}

void EvaluateWorkItemOnWorker(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch;
    EntityAnimationRuntimeState& State = *Item.State;
    AnimationRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;

    State.LocalNotifies.clear();
    State.PreviousMorphWeights = State.ActiveMorphWeights;
    State.ActiveMorphWeights.clear();
    Scratch.ClipMorphScratch.clear();

    // Keep physics ragdoll skeletal matrices intact while still evaluating expressions & auto-blink below!
    const bool HoldRagdollPose = Run.RagdollDriven &&
        (Item.Animator == nullptr || Item.Animator->LocomotionState == LocomotionAnimationState::Ragdoll);
    if (!HoldRagdollPose) {
        Run.RagdollDriven = false;
    }

    if (HoldRagdollPose) {
        // Ragdoll matrices remain authoritative; proceed directly to morph/expression evaluation.
    } else if (Item.Animator == nullptr) {
        InitializeBindPose(Skeleton, Run.LocalPoses);
        ComputeModelAndSkinningMatrices(
            Skeleton,
            Run.LocalPoses,
            Run.ModelSpaceMatrices,
            State.SkinningMatrices,
            Scratch.VisitState
        );
    } else {
        EvaluateAnimatorPose(Item);
    }

    StepItemSpringBones(Item, HoldRagdollPose);
    EvaluateMorphsAndExpressions(Item);
}

void CacheHumanoidJointIndices(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData* Avatar,
    CachedHumanoidJoints& Out
) {
    Out = CachedHumanoidJoints{};
    Out.Resolved = true;
    if (Avatar != nullptr && Avatar->MappedBoneCount() > 0u) {
        Out.Hips = Avatar->FindJointIndex(asset::HumanoidBoneId::Hips);
        if (Out.Hips >= 0) {
            Out.HasHipsTPose = true;
            Out.HipsTPoseModelRotation =
                Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)].TPoseModelRotation;
        }
        Out.Spine = Avatar->FindJointIndex(asset::HumanoidBoneId::Spine);
        Out.Chest = Avatar->FindJointIndex(asset::HumanoidBoneId::Chest);
        Out.UpperChest = Avatar->FindJointIndex(asset::HumanoidBoneId::UpperChest);
        if (Out.UpperChest < 0) {
            Out.UpperChest = Avatar->FindJointIndex(asset::HumanoidBoneId::Chest);
        }
        Out.Neck = Avatar->FindJointIndex(asset::HumanoidBoneId::Neck);
        Out.Head = Avatar->FindJointIndex(asset::HumanoidBoneId::Head);
        if (Out.Head >= 0) {
            Out.HasHeadTPose = true;
            Out.HeadTPoseModelRotation =
                Avatar->Bones[static_cast<usize>(asset::HumanoidBoneId::Head)].TPoseModelRotation;
        }
        Out.LeftEye = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftEye);
        Out.RightEye = Avatar->FindJointIndex(asset::HumanoidBoneId::RightEye);

        Out.LeftThigh = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftUpperLeg);
        Out.LeftCalf = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftLowerLeg);
        Out.LeftFoot = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftFoot);
        Out.LeftToes = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftToes);
        Out.RightThigh = Avatar->FindJointIndex(asset::HumanoidBoneId::RightUpperLeg);
        Out.RightCalf = Avatar->FindJointIndex(asset::HumanoidBoneId::RightLowerLeg);
        Out.RightFoot = Avatar->FindJointIndex(asset::HumanoidBoneId::RightFoot);
        Out.RightToes = Avatar->FindJointIndex(asset::HumanoidBoneId::RightToes);

        Out.LeftUpperArm = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftUpperArm);
        Out.LeftLowerArm = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftLowerArm);
        Out.LeftHand = Avatar->FindJointIndex(asset::HumanoidBoneId::LeftHand);
        Out.RightUpperArm = Avatar->FindJointIndex(asset::HumanoidBoneId::RightUpperArm);
        Out.RightLowerArm = Avatar->FindJointIndex(asset::HumanoidBoneId::RightLowerArm);
        Out.RightHand = Avatar->FindJointIndex(asset::HumanoidBoneId::RightHand);
    }

    // Fall back to plain joint names ("Hips", ...) for any core limb the avatar left unmapped.
    if (Out.Hips < 0) {
        Out.Hips = Skeleton.FindJointIndexByName("Hips");
    }
    if (Out.Head < 0) {
        Out.Head = Skeleton.FindJointIndexByName("Head");
    }
    if (Out.LeftThigh < 0) {
        Out.LeftThigh = Skeleton.FindJointIndexByName("LeftThigh");
    }
    if (Out.LeftCalf < 0) {
        Out.LeftCalf = Skeleton.FindJointIndexByName("LeftCalf");
    }
    if (Out.LeftFoot < 0) {
        Out.LeftFoot = Skeleton.FindJointIndexByName("LeftFoot");
    }
    if (Out.RightThigh < 0) {
        Out.RightThigh = Skeleton.FindJointIndexByName("RightThigh");
    }
    if (Out.RightCalf < 0) {
        Out.RightCalf = Skeleton.FindJointIndexByName("RightCalf");
    }
    if (Out.RightFoot < 0) {
        Out.RightFoot = Skeleton.FindJointIndexByName("RightFoot");
    }
}

}  // namespace

struct AnimationSystem::ImplState {
    world::WorldLifecycleSubscription WorldDestroyedSub;
    std::unordered_map<u64, EntityAnimationRuntimeState> RuntimeStates;
    // World whose AnimationRuntimeComponents the Find*() queries read (the one last stepped or bound).
    world::World* PoseWorld = nullptr;
    asset::AssetManager* PoseAssets = nullptr;
    std::unordered_map<RetargetPairKey, RetargetRigPairPtr, RetargetPairKeyHasher> RigPairs;
    AnimationGraphStore Graphs;
    SpringBoneTuningStore SpringTuning;
    // Tuning snapshot shared read-only by the worker jobs of the current Step().
    SpringBoneTuningParams SpringTuningSnapshot{};
    f64 SpringSimTimeSec = 0.0;
    u32 LastSpringEntities = 0;
    u32 LastSpringJoints = 0;
    u32 LastSpringJointsOverBudget = 0;
    std::vector<EvaluationWorkItem> WorkItems;
    // Motion matching databases by skeleton, avatar, graph profile and graph revision (rebuildable cache).
    std::unordered_map<std::string, std::shared_ptr<const MotionDatabase>> MotionDatabases;
    std::vector<u64> RequiredPoseEntities;
    std::vector<AnimationNotifyEvent> NotifyQueue;

    core::WorldPosition64 ViewerWorldPosition{0.0, 0.0, 0.0};
    AnimationLodThrottleConfig ThrottleConfig{};

    u64 StepsExecuted = 0;
    u32 LastEvaluatedEntities = 0;
    u32 LastThrottledEntities = 0;
    u32 LastEvaluatedJoints = 0;
    f64 LastStepDurationMs = 0.0;

    ResolvedClipRef ResolveClipWithRetarget(
        asset::AssetManager& Assets,
        ClipLeaseSlot& Slot,
        std::string_view LogicalPath,
        const asset::SkeletonAssetData& TargetSkeleton,
        const asset::HumanoidAvatarData* TargetAvatar,
        bool WaitIfLoading
    ) {
        ResolvedClipRef Out{};
        if (LogicalPath.empty()) {
            Slot = ClipLeaseSlot{};
            return Out;
        }

        if (Slot.Path != LogicalPath || !Slot.Lease.IsValid() ||
            Assets.GetAnimationState(Slot.Lease) == asset::AssetLoadState::Unloaded) {
            Slot.Path = std::string(LogicalPath);
            Slot.Lease = Assets.AdoptLease(
                WaitIfLoading ? Assets.LoadAnimationSync(LogicalPath) : Assets.RequestAnimationAsync(LogicalPath)
            );
            Slot.CachedSourceAvatarPath.clear();
            Slot.CachedSourceAvatar.reset();
            Slot.CachedRigPair.reset();
        } else if (WaitIfLoading && Assets.GetAnimationState(Slot.Lease) == asset::AssetLoadState::Loading) {
            Assets.WaitAllPending();
        }

        if (!Slot.Lease.IsValid()) {
            return Out;
        }
        Out.Clip = Assets.GetAnimation(Slot.Lease);
        if (!Out.Clip || Out.Clip->SourceAvatarPath.empty() || TargetAvatar == nullptr) {
            return Out;
        }

        // Cache SourceAvatar per ClipLeaseSlot (only re-querying if unresolved while skeleton loads).
        bool AvatarUnresolved = false;
        if (Slot.CachedSourceAvatar) {
            for (const asset::HumanoidBoneMapping& Bone : Slot.CachedSourceAvatar->Bones) {
                if (!Bone.JointName.empty() && Bone.JointIndex < 0) {
                    AvatarUnresolved = true;
                    break;
                }
            }
        }
        if (!Slot.CachedSourceAvatar || Slot.CachedSourceAvatarPath != Out.Clip->SourceAvatarPath || AvatarUnresolved) {
            Slot.CachedSourceAvatarPath = Out.Clip->SourceAvatarPath;
            Slot.CachedSourceAvatar = Assets.FindOrLoadAvatar(Out.Clip->SourceAvatarPath);
            Slot.CachedRigPair.reset();
        }

        const asset::HumanoidAvatarPtr& SourceAvatar = Slot.CachedSourceAvatar;
        if (!SourceAvatar || SourceAvatar->SkeletonLogicalPath.empty()) {
            return Out;
        }
        if (SourceAvatar->SkeletonLogicalPath == TargetSkeleton.LogicalPath) {
            return Out;
        }

        if (Slot.SourceSkeletonPath != SourceAvatar->SkeletonLogicalPath || !Slot.SourceSkeletonLease.IsValid() ||
            Assets.GetSkeletonState(Slot.SourceSkeletonLease) == asset::AssetLoadState::Unloaded) {
            Slot.SourceSkeletonPath = SourceAvatar->SkeletonLogicalPath;
            Slot.SourceSkeletonLease = Assets.AdoptLease(
                WaitIfLoading ? Assets.LoadSkeletonSync(SourceAvatar->SkeletonLogicalPath)
                              : Assets.RequestSkeletonAsync(SourceAvatar->SkeletonLogicalPath)
            );
            Slot.CachedRigPair.reset();
        } else if (
            WaitIfLoading && Assets.GetSkeletonState(Slot.SourceSkeletonLease) == asset::AssetLoadState::Loading
        ) {
            Assets.WaitAllPending();
        }

        if (Slot.SourceSkeletonLease.IsValid()) {
            Out.SourceSkeleton = Assets.GetSkeleton(Slot.SourceSkeletonLease);
        }
        if (!Out.SourceSkeleton) {
            return Out;
        }

        // Re-resolve SourceAvatar once its SourceSkeleton finishes async loading.
        if (AvatarUnresolved) {
            Slot.CachedSourceAvatar = Assets.FindOrLoadAvatar(Out.Clip->SourceAvatarPath);
            Slot.CachedRigPair.reset();
        }

        if (Slot.CachedRigPair && Slot.CachedSourceSkeletonHash == Out.SourceSkeleton->ContentHash &&
            Slot.CachedTargetSkeletonHash == TargetSkeleton.ContentHash && Slot.CachedTargetAvatarPtr == TargetAvatar) {
            Out.RigPair = Slot.CachedRigPair;
            return Out;
        }

        const RetargetPairKey PairKey{
            .SourceSkeletonHash = Out.SourceSkeleton->ContentHash,
            .TargetSkeletonHash = TargetSkeleton.ContentHash,
        };
        if (const auto FoundPair = RigPairs.find(PairKey); FoundPair != RigPairs.end()) {
            Out.RigPair = FoundPair->second;
        } else {
            auto Built = std::make_shared<const RetargetRigPair>(
                BuildRetargetRigPair(Out.SourceSkeleton.get(), *Slot.CachedSourceAvatar, TargetSkeleton, *TargetAvatar)
            );
            RigPairs.emplace(PairKey, Built);
            Out.RigPair = std::move(Built);
        }

        Slot.CachedSourceSkeletonHash = Out.SourceSkeleton->ContentHash;
        Slot.CachedTargetSkeletonHash = TargetSkeleton.ContentHash;
        Slot.CachedTargetAvatarPtr = TargetAvatar;
        Slot.CachedRigPair = Out.RigPair;
        return Out;
    }

    void ResolveTurnAround(
        asset::AssetManager& Assets,
        EntityAnimationRuntimeState& State,
        EvaluationWorkItem& Item,
        const asset::SkeletonAssetData& Skeleton,
        bool WaitIfLoading
    ) {
        bool AllLoaded = true;
        const TurnAroundDescription& Settings = Item.GraphProfile->TurnAround;
        for (const std::vector<std::string>* Paths : {&Settings.Clips, &Settings.RunClips}) {
            for (const std::string& ClipPath : *Paths) {
                ClipLeaseSlot& Slot = State.GraphClipLeases[ClipPath];
                Item.TurnAroundClips.push_back(
                    ResolveClipWithRetarget(Assets, Slot, ClipPath, Skeleton, State.Avatar.get(), WaitIfLoading)
                );
                AllLoaded = AllLoaded && Item.TurnAroundClips.back().Clip != nullptr;
            }
        }
        if (!AllLoaded) {
            Item.TurnAroundClips.clear();
        }
    }

    // Resolves the profile's motion matching clips and finds (or builds, once every clip is loaded) the database.
    void ResolveMotionMatching(
        asset::AssetManager& Assets,
        EntityAnimationRuntimeState& State,
        EvaluationWorkItem& Item,
        const asset::SkeletonAssetData& Skeleton,
        bool WaitIfLoading
    ) {
        const MotionMatchingDescription& Settings = Item.GraphProfile->MotionMatching;
        State.MotionDatabaseFrames = 0;
        if (!Settings.IsEnabled()) {
            return;
        }
        Item.MotionSettings = &Settings;
        bool AllLoaded = true;
        Item.MotionClips.reserve(Settings.Clips.size());
        for (const std::string& ClipPath : Settings.Clips) {
            ClipLeaseSlot& Slot = State.GraphClipLeases[ClipPath];
            Item.MotionClips.push_back(
                ResolveClipWithRetarget(Assets, Slot, ClipPath, Skeleton, State.Avatar.get(), WaitIfLoading)
            );
            AllLoaded = AllLoaded && Item.MotionClips.back().Clip != nullptr;
        }
        if (!AllLoaded || State.Joints.Hips < 0 || State.Joints.LeftFoot < 0 || State.Joints.RightFoot < 0) {
            return;
        }
        const std::string Key = Skeleton.LogicalPath + "|" + State.CachedAvatarPath + "|" + Item.GraphProfile->Name +
            "|" + std::to_string(Graphs.GetRevision());
        if (const auto Found = MotionDatabases.find(Key); Found != MotionDatabases.end()) {
            Item.MotionDatabasePtr = Found->second;
            State.MotionDatabaseFrames = static_cast<u32>(Found->second->Frames.size());
            return;
        }
        std::vector<f32> Durations;
        Durations.reserve(Item.MotionClips.size());
        for (const ResolvedClipRef& Ref : Item.MotionClips) {
            Durations.push_back(Ref.Clip->DurationSec);
        }
        AnimationWorkerScratch BuildScratch;
        const std::vector<ResolvedClipRef>& Clips = Item.MotionClips;
        const MotionClipSampler Sampler = [&](u32 ClipIndex, f32 TimeSec, std::vector<JointLocalTransform>& OutPose) {
            SampleResolvedClip(Skeleton, Clips[ClipIndex], TimeSec, false, OutPose, BuildScratch, nullptr);
        };
        auto Built = std::make_shared<const MotionDatabase>(BuildMotionDatabase(
            Skeleton,
            MotionFeatureJoints{
                .Hips = State.Joints.Hips,
                .LeftFoot = State.Joints.LeftFoot,
                .RightFoot = State.Joints.RightFoot,
            },
            Settings.Clips,
            Durations,
            Settings.Variants,
            Sampler,
            Settings.Weights
        ));
        PLANA_LOG_INFO(
            "Animation",
            "Motion matching database '{}': {} frames from {} clips x {} variants",
            Item.GraphProfile->Name,
            Built->Frames.size(),
            Settings.Clips.size(),
            std::max<usize>(1, Settings.Variants.size())
        );
        MotionDatabases.emplace(Key, Built);
        State.MotionDatabaseFrames = static_cast<u32>(Built->Frames.size());
        Item.MotionDatabasePtr = std::move(Built);
    }

    [[nodiscard]] const EntityAnimationRuntimeState* FindResolvedState(world::EntityId Entity) const noexcept {
        if (!Entity.IsValid()) {
            return nullptr;
        }
        const auto Found = RuntimeStates.find(Entity.Pack64());
        if (Found == RuntimeStates.end()) {
            return nullptr;
        }
        if (Found->second.MasterPoseEntity.IsValid() && Found->second.MasterPoseEntity != Entity) {
            const auto MasterIt = RuntimeStates.find(Found->second.MasterPoseEntity.Pack64());
            if (MasterIt != RuntimeStates.end()) {
                return &MasterIt->second;
            }
        }
        return &Found->second;
    }
};

AnimationSystem::AnimationSystem()
    : Impl(std::make_unique<ImplState>()) {}

AnimationSystem::~AnimationSystem() {
    if (Impl) {
        Impl->WorldDestroyedSub.Reset();
        Impl->RuntimeStates.clear();
    }
}

void AnimationSystem::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<SkeletalMeshComponent>();
    TargetWorld.RegisterComponent<AnimatorComponent>();
    TargetWorld.RegisterComponent<FootPlacementComponent>();
    TargetWorld.RegisterComponent<FootLockComponent>();
    TargetWorld.RegisterComponent<LocomotionLeanComponent>();
    TargetWorld.RegisterComponent<StrideWarpingComponent>();
    TargetWorld.RegisterComponent<LandingAbsorptionComponent>();
    TargetWorld.RegisterComponent<CrouchPoseComponent>();
    TargetWorld.RegisterComponent<LookAtIkComponent>();
    TargetWorld.RegisterComponent<HandIkComponent>();
    TargetWorld.RegisterComponent<ExpressionComponent>();
    TargetWorld.RegisterComponent<SocketAttachmentComponent>();
    TargetWorld.RegisterComponent<SpringBoneComponent>();
    TargetWorld.RegisterComponent<AnimationRuntimeComponent>();
}

void AnimationSystem::BindWorldLifecycle(world::World& TargetWorld) {
    if (!Impl) {
        return;
    }
    Impl->PoseWorld = &TargetWorld;
    Impl->WorldDestroyedSub = TargetWorld.SubscribeEntityDestroyed(
        [this](world::World& /*SourceWorld*/, world::EntityId DestroyedEntity, const core::Uuid& /*Id*/) {
            if (Impl) {
                Impl->RuntimeStates.erase(DestroyedEntity.Pack64());
            }
        }
    );
}

void AnimationSystem::ResetCaches() {
    if (Impl) {
        Impl->RuntimeStates.clear();
        Impl->RigPairs.clear();
        Impl->MotionDatabases.clear();
        Impl->WorkItems.clear();
        Impl->RequiredPoseEntities.clear();
        Impl->NotifyQueue.clear();
        Impl->LastEvaluatedEntities = 0;
        Impl->LastThrottledEntities = 0;
        Impl->LastEvaluatedJoints = 0;
        Impl->LastSpringEntities = 0;
        Impl->LastSpringJoints = 0;
        Impl->LastSpringJointsOverBudget = 0;
    }
}

void AnimationSystem::ResetState() {
    ResetCaches();
    if (Impl) {
        Impl->SpringSimTimeSec = 0.0;
    }
}

AnimationGraphStore& AnimationSystem::GetGraphStore() noexcept {
    return Impl->Graphs;
}

const AnimationGraphStore& AnimationSystem::GetGraphStore() const noexcept {
    return Impl->Graphs;
}

SpringBoneTuningStore& AnimationSystem::GetSpringBoneTuning() noexcept {
    return Impl->SpringTuning;
}

const SpringBoneTuningStore& AnimationSystem::GetSpringBoneTuning() const noexcept {
    return Impl->SpringTuning;
}

void AnimationSystem::SetViewerWorldPosition(const core::WorldPosition64& ViewerPosition) noexcept {
    if (Impl) {
        Impl->ViewerWorldPosition = ViewerPosition;
    }
}

void AnimationSystem::SetLodThrottleConfig(const AnimationLodThrottleConfig& Config) noexcept {
    if (Impl) {
        Impl->ThrottleConfig = Config;
    }
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void AnimationSystem::Step(
    world::World& TargetWorld,
    asset::AssetManager& Assets,
    core::JobSystem& Jobs,
    f32 DeltaSec,
    bool WaitForAssets
) {
    PLANA_PROFILE_SCOPE("AnimationSystem::Step");
    core::Timer StepTimer;

    Impl->PoseWorld = &TargetWorld;
    Impl->PoseAssets = &Assets;
    Impl->WorkItems.clear();
    Impl->RequiredPoseEntities.clear();
    TargetWorld.EachDeterministic<SkeletalMeshComponent>([&](world::EntityId Entity,
                                                             const SkeletalMeshComponent& SkeletonMesh) {
        if (SkeletonMesh.Visible && SkeletonMesh.MasterPose.IsSet()) {
            const world::EntityId MasterEntity = TargetWorld.Resolve(SkeletonMesh.MasterPose);
            if (MasterEntity.IsValid() && MasterEntity != Entity) {
                Impl->RequiredPoseEntities.push_back(MasterEntity.Pack64());
            }
        }
    });
    TargetWorld.EachDeterministic<SocketAttachmentComponent>([&](world::EntityId AttachEntity,
                                                                 const SocketAttachmentComponent& SocketComponent) {
        if (!SocketComponent.Enabled || SocketComponent.SocketName.empty()) {
            return;
        }
        const world::EntityId HostEntity = TargetWorld.Resolve(SocketComponent.Target);
        if (HostEntity.IsValid() && HostEntity != AttachEntity) {
            Impl->RequiredPoseEntities.push_back(HostEntity.Pack64());
        }
    });
    std::ranges::sort(Impl->RequiredPoseEntities);
    u32 ThrottledCount = 0;

    // Every SkeletalMesh entity carries its animation state in an AnimationRuntimeComponent. Add the missing ones
    // before any pointer into that pool is taken (the work items below hold them while the jobs run).
    std::vector<world::EntityId> MissingCarried;
    TargetWorld.EachDeterministic<SkeletalMeshComponent>([&](world::EntityId Entity, const SkeletalMeshComponent&) {
        if (TargetWorld.TryGet<AnimationRuntimeComponent>(Entity) == nullptr) {
            MissingCarried.push_back(Entity);
        }
    });
    for (const world::EntityId Entity : MissingCarried) {
        TargetWorld.AddOrReplace<AnimationRuntimeComponent>(Entity, AnimationRuntimeComponent{});
    }

    // SpringBone wind is a pure function of accumulated simulation time (no wall clock / RNG).
    if (std::isfinite(DeltaSec) && DeltaSec > 0.0f) {
        Impl->SpringSimTimeSec += static_cast<f64>(DeltaSec);
    }
    Impl->SpringTuningSnapshot = Impl->SpringTuning.GetParams();
    u32 SpringEntityCount = 0;
    u32 SpringJointCount = 0;
    u32 SpringJointsOverBudget = 0;
    const bool Advancing = std::isfinite(DeltaSec) && DeltaSec > 0.0f;

    TargetWorld.EachDeterministic<SkeletalMeshComponent>([&](world::EntityId Entity,
                                                             SkeletalMeshComponent& SkeletonMesh) {
        EntityAnimationRuntimeState& State = Impl->RuntimeStates[Entity.Pack64()];
        auto* Animator = TargetWorld.TryGet<AnimatorComponent>(Entity);
        // External clock drive: consumed by every advancing step before any early out (the driver sets it again
        // before each tick), so a removed driver releases the Animator on the next tick. Zero-dt refreshes keep the
        // last tick's drive instead of falling back to the authored clip for one frame.
        bool ExternalDrive = false;
        if (Animator != nullptr) {
            if (Advancing) {
                ExternalDrive = std::exchange(Animator->ExternalDriveActive, false);
                Animator->ExternalDriveApplied = ExternalDrive;
            } else {
                ExternalDrive = Animator->ExternalDriveActive || Animator->ExternalDriveApplied;
            }
        }
        auto* const CarriedPtr = TargetWorld.TryGet<AnimationRuntimeComponent>(Entity);
        if (CarriedPtr == nullptr) {
            return;
        }
        AnimationRuntimeComponent& Run = *CarriedPtr;

        // Zero-Copy MasterPose follower entities reuse their master entity's evaluated pose when
        // skeletons are content-hash compatible!
        if (SkeletonMesh.MasterPose.IsSet()) {
            const world::EntityId MasterEntity = TargetWorld.Resolve(SkeletonMesh.MasterPose);
            if (MasterEntity.IsValid() && MasterEntity != Entity) {
                bool CompatibleMaster = true;
                if (!SkeletonMesh.SkeletonAssetPath.empty()) {
                    if (const auto* MasterSkeletonMesh = TargetWorld.TryGet<SkeletalMeshComponent>(MasterEntity);
                        MasterSkeletonMesh != nullptr && !MasterSkeletonMesh->SkeletonAssetPath.empty()) {
                        const std::string FollowerCooked = Assets.ResolveCookedPath(SkeletonMesh.SkeletonAssetPath);
                        const std::string MasterCooked =
                            Assets.ResolveCookedPath(MasterSkeletonMesh->SkeletonAssetPath);
                        if (!FollowerCooked.empty() && !MasterCooked.empty() && FollowerCooked != MasterCooked) {
                            CompatibleMaster = false;
                        }
                    }
                }
                if (CompatibleMaster) {
                    State.MasterPoseEntity = MasterEntity;
                    return;
                }
            }
        }
        State.MasterPoseEntity = {};

        const bool RequiredByFollower = std::ranges::binary_search(Impl->RequiredPoseEntities, Entity.Pack64());
        if ((!SkeletonMesh.Visible && !RequiredByFollower) || SkeletonMesh.SkeletonAssetPath.empty()) {
            return;
        }

        if (State.CachedSkeletonPath != SkeletonMesh.SkeletonAssetPath || !State.SkeletonLease.IsValid() ||
            Assets.GetSkeletonState(State.SkeletonLease) == asset::AssetLoadState::Unloaded) {
            State.CachedSkeletonPath = SkeletonMesh.SkeletonAssetPath;
            State.SkeletonLease = Assets.AdoptLease(
                WaitForAssets ? Assets.LoadSkeletonSync(SkeletonMesh.SkeletonAssetPath)
                              : Assets.RequestSkeletonAsync(SkeletonMesh.SkeletonAssetPath)
            );
            State.Joints.Resolved = false;
            State.Avatar.reset();
        } else if (WaitForAssets && Assets.GetSkeletonState(State.SkeletonLease) == asset::AssetLoadState::Loading) {
            Assets.WaitAllPending();
        }

        if (!State.SkeletonLease.IsValid()) {
            return;
        }
        asset::SkeletonAssetPtr SkeletonPtr = Assets.GetSkeleton(State.SkeletonLease);
        if (!SkeletonPtr || SkeletonPtr->Joints.empty()) {
            return;
        }

        const std::string DesiredAvatarKey =
            SkeletonMesh.AvatarAssetPath.empty() ? SkeletonMesh.SkeletonAssetPath : SkeletonMesh.AvatarAssetPath;
        if (!State.Avatar || State.CachedAvatarPath != DesiredAvatarKey) {
            State.CachedAvatarPath = DesiredAvatarKey;
            State.Avatar = Assets.FindOrLoadAvatar(DesiredAvatarKey);
            State.Joints.Resolved = false;
        }
        if (!State.Joints.Resolved) {
            CacheHumanoidJointIndices(*SkeletonPtr, State.Avatar.get(), State.Joints);
            // The cached clip-start yaw was measured against the previous Hips joint / T-pose.
            State.RootYawBaseValid = false;
        }

        auto* TransformComponent = TargetWorld.TryGet<world::TransformComponent>(Entity);
        // An external drive evaluates on a copy, so the authored Animator fields stay as they are.
        if (ExternalDrive) {
            State.DrivenAnimator = *Animator;
            State.DrivenAnimator.Mode = AnimationPlaybackMode::SingleClip;
            State.DrivenAnimator.ClipAssetPath = Animator->ExternalClipPath;
            State.DrivenAnimator.Looping = false;
            State.DrivenAnimator.Playing = false;
            State.DrivenAnimator.CurrentTimeSec = Animator->ExternalTimeSec;
            Animator = &State.DrivenAnimator;
        }

        // SpringBone secondary physics is opt-in per entity (SpringBoneComponent) and needs cooked
        // avatar spring data. Rig (re)builds allocate here on the main thread, never inside the jobs.
        const auto* SpringComponent = TargetWorld.TryGet<SpringBoneComponent>(Entity);
        const bool SpringActive = SpringComponent != nullptr && SpringComponent->Enabled &&
            Impl->SpringTuningSnapshot.Enabled && State.Avatar != nullptr && !State.Avatar->SpringBones.IsEmpty();
        if (SpringActive) {
            if (!State.SpringRig.RigBuilt || State.SpringRigAvatar != State.Avatar ||
                State.SpringRigSkeleton != SkeletonPtr ||
                State.SpringRigMaxJoints != Impl->SpringTuningSnapshot.MaxJointsPerEntity) {
                BuildSpringBoneRig(
                    *SkeletonPtr,
                    State.Avatar->SpringBones,
                    Impl->SpringTuningSnapshot.MaxJointsPerEntity,
                    State.SpringRig
                );
                State.SpringRigAvatar = State.Avatar;
                State.SpringRigSkeleton = SkeletonPtr;
                State.SpringRigMaxJoints = Impl->SpringTuningSnapshot.MaxJointsPerEntity;
                if (State.SpringRig.JointsOverBudget > 0u) {
                    PLANA_LOG_WARN(
                        "Animation",
                        "SpringBone budget of {} joints per entity leaves {} swinging joints unsimulated; raise "
                        "solver.max_joints_per_entity",
                        Impl->SpringTuningSnapshot.MaxJointsPerEntity,
                        State.SpringRig.JointsOverBudget
                    );
                }
            }
            ++SpringEntityCount;
            // Sized on the main thread; a rebuilt rig with the same layout keeps the carried swing.
            PrepareSpringBoneSimulation(State.SpringRig, Run.SpringSim);
            SpringJointCount += static_cast<u32>(State.SpringRig.SimJoints.size());
            SpringJointsOverBudget += State.SpringRig.JointsOverBudget;
        } else if (Run.SpringSim.SimInitialized) {
            // Disabled at runtime: forget the swing so re-enabling restarts from the animated pose.
            ResetSpringBoneSimulation(Run.SpringSim);
        }

        // Distant crowd animation update throttling (never throttles RootMotion or Ragdoll!).
        f32 EffectiveDeltaSec = DeltaSec;
        bool GraphExtractsRootMotion = false;
        if (Animator != nullptr && Animator->LocomotionState != LocomotionAnimationState::Grounded) {
            if (const AnimationGraphProfile* Profile = Impl->Graphs.FindProfile(Animator->AnimationGraphProfile)) {
                const char* StateKey = (Animator->LocomotionState == LocomotionAnimationState::CustomState &&
                                        !Animator->CustomStateName.empty())
                    ? Animator->CustomStateName.c_str()
                    : LocomotionAnimationStateToKey(Animator->LocomotionState);
                if (const auto StIt = Profile->StateClips.find(StateKey); StIt != Profile->StateClips.end()) {
                    GraphExtractsRootMotion = StIt->second.ExtractRootMotion;
                }
            }
        }
        const bool CanThrottle = Impl->ThrottleConfig.Enabled && TransformComponent != nullptr &&
            !Run.ModelSpaceMatrices.empty() && !Run.RagdollDriven &&
            (Animator == nullptr ||
             (!Animator->EnableRootMotion && !GraphExtractsRootMotion &&
              Animator->LocomotionState != LocomotionAnimationState::CustomState &&
              Animator->LocomotionState != LocomotionAnimationState::Ragdoll));
        if (CanThrottle && DeltaSec > 0.0f) {
            const core::DVec3 ViewDelta = TransformComponent->Position.OffsetFrom(Impl->ViewerWorldPosition);
            const f64 DistanceM = std::sqrt(glm::dot(ViewDelta, ViewDelta));
            u32 Stride = 1u;
            if (DistanceM >= static_cast<f64>(Impl->ThrottleConfig.QuarterRateDistanceM)) {
                Stride = 4u;
            } else if (DistanceM >= static_cast<f64>(Impl->ThrottleConfig.HalfRateDistanceM)) {
                Stride = 2u;
            }
            Run.AccumulatedThrottleSec += DeltaSec;
            if (Stride > 1u && ((static_cast<u64>(Entity.Index) + Impl->StepsExecuted) % Stride) != 0ULL) {
                ++ThrottledCount;
                return;
            }
            EffectiveDeltaSec = Run.AccumulatedThrottleSec;
            Run.AccumulatedThrottleSec = 0.0f;
        } else {
            Run.AccumulatedThrottleSec = 0.0f;
        }

        EvaluationWorkItem Item{};
        Item.Entity = Entity;
        Item.EffectiveDeltaSec = EffectiveDeltaSec;
        Item.SkeletonMesh = &SkeletonMesh;
        Item.Animator = Animator;
        Item.ExternalDrive = ExternalDrive;
        Item.FootComponent = TargetWorld.TryGet<FootPlacementComponent>(Entity);
        Item.FootLock = TargetWorld.TryGet<FootLockComponent>(Entity);
        Item.Lean = TargetWorld.TryGet<LocomotionLeanComponent>(Entity);
        Item.StrideWarping = TargetWorld.TryGet<StrideWarpingComponent>(Entity);
        Item.Landing = TargetWorld.TryGet<LandingAbsorptionComponent>(Entity);
        Item.Crouch = TargetWorld.TryGet<CrouchPoseComponent>(Entity);
        Item.LookAtComponent = TargetWorld.TryGet<LookAtIkComponent>(Entity);
        Item.HandComponent = TargetWorld.TryGet<HandIkComponent>(Entity);
        Item.Expression = TargetWorld.TryGet<ExpressionComponent>(Entity);
        if (TransformComponent != nullptr) {
            Item.EntityWorldPosition = TransformComponent->Position;
            Item.EntityWorldRotation = TransformComponent->Rotation;
            Item.EntityWorldScale = TransformComponent->Scale;
        }
        Item.State = &State;
        Item.Carried = &Run;
        Item.Skeleton = SkeletonPtr;
        if (SpringActive && !State.SpringRig.SimJoints.empty()) {
            Item.SpringComponent = SpringComponent;
            Item.SpringTuning = &Impl->SpringTuningSnapshot;
            Item.TickDeltaSec = DeltaSec;
            Item.SpringSimTimeSec = Impl->SpringSimTimeSec;
        }

        if (Animator != nullptr) {
            Item.GraphProfile = Impl->Graphs.FindProfile(Animator->AnimationGraphProfile);

            if (Animator->Mode == AnimationPlaybackMode::SingleClip) {
                Item.SingleClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[0],
                    Animator->ClipAssetPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );
            } else if (Animator->Mode == AnimationPlaybackMode::AnimationGraph && Item.GraphProfile != nullptr) {
                Item.GraphSamples2D.reserve(Item.GraphProfile->LocomotionSamples2D.size());
                for (const BlendSpaceSample2D& Sample : Item.GraphProfile->LocomotionSamples2D) {
                    ClipLeaseSlot& Slot = State.GraphClipLeases[Sample.ClipPath];
                    Item.GraphSamples2D.push_back(
                        EvaluateSampleInput{
                            .Ref = Impl->ResolveClipWithRetarget(
                                Assets,
                                Slot,
                                Sample.ClipPath,
                                *SkeletonPtr,
                                State.Avatar.get(),
                                WaitForAssets
                            ),
                            .VelocityLocal = Sample.VelocityLocal,
                            .PlaybackScale = Sample.PlaybackScale,
                        }
                    );
                }
                Impl->ResolveMotionMatching(Assets, State, Item, *SkeletonPtr, WaitForAssets);
                Impl->ResolveTurnAround(Assets, State, Item, *SkeletonPtr, WaitForAssets);
                if (Animator->LocomotionState != LocomotionAnimationState::Grounded) {
                    const char* StateKey = (Animator->LocomotionState == LocomotionAnimationState::CustomState &&
                                            !Animator->CustomStateName.empty())
                        ? Animator->CustomStateName.c_str()
                        : LocomotionAnimationStateToKey(Animator->LocomotionState);
                    if (const auto StIt = Item.GraphProfile->StateClips.find(StateKey);
                        StIt != Item.GraphProfile->StateClips.end()) {
                        ClipLeaseSlot& Slot = State.GraphClipLeases[StIt->second.ClipPath];
                        Item.ActiveStateClip = Impl->ResolveClipWithRetarget(
                            Assets,
                            Slot,
                            StIt->second.ClipPath,
                            *SkeletonPtr,
                            State.Avatar.get(),
                            WaitForAssets
                        );
                        Item.ActiveStateLooping = StIt->second.Looping;
                        Item.ActiveStateExtractsRootMotion = StIt->second.ExtractRootMotion;
                        Item.ActiveStateOnFinish = StIt->second.OnFinishState;
                        Item.MovingStateSpeedMps = StIt->second.MovingSpeedMps;
                        Item.FallStartSec = StIt->second.FallStartSec;
                        for (const std::string& ClipPath : StIt->second.MovingClips) {
                            Item.MovingStateClips.push_back(Impl->ResolveClipWithRetarget(
                                Assets,
                                State.GraphClipLeases[ClipPath],
                                ClipPath,
                                *SkeletonPtr,
                                State.Avatar.get(),
                                WaitForAssets
                            ));
                        }
                    } else if (
                        Animator->LocomotionState == LocomotionAnimationState::CustomState &&
                        !Animator->OverrideClipPath.empty()
                    ) {
                        Item.ActiveStateClip = Impl->ResolveClipWithRetarget(
                            Assets,
                            State.FixedClipLeases[5],
                            Animator->OverrideClipPath,
                            *SkeletonPtr,
                            State.Avatar.get(),
                            WaitForAssets
                        );
                        Item.ActiveStateLooping = true;
                        Item.ActiveStateExtractsRootMotion = false;
                    }
                }
            } else {
                Item.IdleClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[1],
                    Animator->IdleClipPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );
                Item.WalkClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[2],
                    Animator->WalkClipPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );
                Item.RunClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[3],
                    Animator->RunClipPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );
                Item.JumpClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[4],
                    Animator->JumpClipPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );
                Item.OverrideClip = Impl->ResolveClipWithRetarget(
                    Assets,
                    State.FixedClipLeases[5],
                    Animator->OverrideClipPath,
                    *SkeletonPtr,
                    State.Avatar.get(),
                    WaitForAssets
                );

                if (Item.GraphProfile != nullptr && Animator->LocomotionState != LocomotionAnimationState::Grounded &&
                    Animator->LocomotionState != LocomotionAnimationState::Jumping) {
                    const char* StateKey = (Animator->LocomotionState == LocomotionAnimationState::CustomState &&
                                            !Animator->CustomStateName.empty())
                        ? Animator->CustomStateName.c_str()
                        : LocomotionAnimationStateToKey(Animator->LocomotionState);
                    if (const auto StIt = Item.GraphProfile->StateClips.find(StateKey);
                        StIt != Item.GraphProfile->StateClips.end()) {
                        ClipLeaseSlot& Slot = State.GraphClipLeases[StIt->second.ClipPath];
                        Item.ActiveStateClip = Impl->ResolveClipWithRetarget(
                            Assets,
                            Slot,
                            StIt->second.ClipPath,
                            *SkeletonPtr,
                            State.Avatar.get(),
                            WaitForAssets
                        );
                        Item.ActiveStateLooping = StIt->second.Looping;
                        Item.ActiveStateExtractsRootMotion = StIt->second.ExtractRootMotion;
                        Item.ActiveStateOnFinish = StIt->second.OnFinishState;
                        if (Animator->LocomotionState == LocomotionAnimationState::CustomState &&
                            !Item.OverrideClip.Clip) {
                            Item.OverrideClip = Item.ActiveStateClip;
                        }
                    }
                }
            }

            // Resolve optional Upper-Body layer clip (from GraphProfile or direct clip path).
            if (!Animator->UpperBodyAction.empty() && Animator->UpperBodyWeight > 1e-3f) {
                std::string LayerClipPath;
                if (Item.GraphProfile != nullptr) {
                    if (const auto LayerIt = Item.GraphProfile->UpperBodyLayers.find(Animator->UpperBodyAction);
                        LayerIt != Item.GraphProfile->UpperBodyLayers.end()) {
                        LayerClipPath = LayerIt->second.ClipPath;
                        Item.UpperLayerAdditive = LayerIt->second.Additive;
                        Item.UpperLayerLooping = LayerIt->second.Looping;
                        Item.UpperSpineFeather = LayerIt->second.SpineFeatherWeight;
                        Item.UpperChestFeather = LayerIt->second.ChestFeatherWeight;
                    }
                }
                if (LayerClipPath.empty() && Animator->UpperBodyAction.find('/') != std::string::npos) {
                    LayerClipPath = Animator->UpperBodyAction;
                }
                if (!LayerClipPath.empty()) {
                    ClipLeaseSlot& Slot = State.GraphClipLeases[LayerClipPath];
                    Item.UpperLayerClip = Impl->ResolveClipWithRetarget(
                        Assets,
                        Slot,
                        LayerClipPath,
                        *SkeletonPtr,
                        State.Avatar.get(),
                        WaitForAssets
                    );
                }
            }
        }

        Impl->WorkItems.push_back(std::move(Item));
    });

    if (Impl->WorkItems.size() >= 2u && Jobs.IsInitialized()) {
        const core::JobHandle Batch =
            Jobs.ParallelFor(static_cast<u32>(Impl->WorkItems.size()), 1u, [&](u32 Begin, u32 End) {
                for (u32 Index = Begin; Index < End; ++Index) {
                    EvaluateWorkItemOnWorker(Impl->WorkItems[Index]);
                }
            });
        Jobs.Wait(Batch);
    } else {
        for (EvaluationWorkItem& Item : Impl->WorkItems) {
            EvaluateWorkItemOnWorker(Item);
        }
    }

    constexpr usize MaxQueuedNotifies = 2048u;
    u32 TotalJoints = 0;
    for (const EvaluationWorkItem& Item : Impl->WorkItems) {
        TotalJoints += static_cast<u32>(Item.State->SkinningMatrices.size());
        for (const AnimationNotifyEvent& Event : Item.State->LocalNotifies) {
            Impl->NotifyQueue.push_back(Event);
        }
    }
    if (Impl->NotifyQueue.size() > MaxQueuedNotifies) {
        const usize Overflow = Impl->NotifyQueue.size() - MaxQueuedNotifies;
        Impl->NotifyQueue.erase(
            Impl->NotifyQueue.begin(),
            Impl->NotifyQueue.begin() + static_cast<std::ptrdiff_t>(Overflow)
        );
    }

    // Sync Bone Socket attachments (SocketAttachmentComponent -> TransformComponent) in EntityId
    // order.
    bool AnySocketSynced = false;
    TargetWorld.EachDeterministic<SocketAttachmentComponent, world::TransformComponent>(
        [&](world::EntityId AttachEntity,
            const SocketAttachmentComponent& SocketComponent,
            world::TransformComponent& AttachTransform) {
            if (!SocketComponent.Enabled || SocketComponent.SocketName.empty()) {
                return;
            }
            const world::EntityId HostEntity = TargetWorld.Resolve(SocketComponent.Target);
            if (!HostEntity.IsValid() || HostEntity == AttachEntity) {
                return;
            }

            const EntityAnimationRuntimeState* HostState = Impl->FindResolvedState(HostEntity);
            const auto* HostTransform = TargetWorld.TryGet<world::TransformComponent>(HostEntity);
            const std::span<const core::Mat4> HostModelMatrices = FindModelSpaceMatrices(HostEntity);
            if (HostState == nullptr || HostTransform == nullptr || HostModelMatrices.empty()) {
                return;
            }

            i32 JointIndex = -1;
            core::Vec3 SocketOffset = SocketComponent.LocalOffset;
            core::Quat SocketRotation = SocketComponent.LocalRotation;
            core::Vec3 SocketScale = SocketComponent.LocalScale;

            if (HostState->Avatar != nullptr) {
                if (const asset::BoneSocketDescription* SocketDescription =
                        HostState->Avatar->FindSocket(SocketComponent.SocketName);
                    SocketDescription != nullptr && SocketDescription->JointIndex >= 0) {
                    JointIndex = SocketDescription->JointIndex;
                    SocketOffset = SocketDescription->LocalOffset +
                        (SocketDescription->LocalRotation * SocketComponent.LocalOffset);
                    SocketRotation = glm::normalize(SocketDescription->LocalRotation * SocketComponent.LocalRotation);
                    SocketScale = SocketDescription->LocalScale * SocketComponent.LocalScale;
                }
            }
            if (JointIndex < 0 && HostState->SkeletonLease.IsValid()) {
                if (const asset::SkeletonAssetPtr HostSkeleton = Assets.GetSkeleton(HostState->SkeletonLease)) {
                    JointIndex = HostSkeleton->FindJointIndexByName(SocketComponent.SocketName);
                }
            }
            if (JointIndex < 0 || std::cmp_greater_equal(JointIndex, HostModelMatrices.size())) {
                return;
            }

            const core::Mat4& JointModelMatrix = HostModelMatrices[static_cast<usize>(JointIndex)];
            const core::Mat4 LocalSocketMatrix = glm::translate(core::Mat4{1.0f}, SocketOffset) *
                glm::mat4_cast(SocketRotation) * glm::scale(core::Mat4{1.0f}, SocketScale);
            const core::Mat4 CombinedModel = JointModelMatrix * LocalSocketMatrix;

            const core::Vec3 ScaledOffset =
                HostTransform->Rotation * (core::Vec3{CombinedModel[3]} * HostTransform->Scale);
            AttachTransform.Position = HostTransform->Position.Translated(ScaledOffset);
            AttachTransform.Rotation = glm::normalize(HostTransform->Rotation * core::ExtractRotation(CombinedModel));
            AttachTransform.Scale = SocketScale * HostTransform->Scale;
            AnySocketSynced = true;
        }
    );

    if (AnySocketSynced) {
        TargetWorld.SyncTransforms();
    }

    Impl->LastEvaluatedEntities = static_cast<u32>(Impl->WorkItems.size());
    Impl->LastThrottledEntities = ThrottledCount;
    Impl->LastEvaluatedJoints = TotalJoints;
    Impl->LastSpringEntities = SpringEntityCount;
    Impl->LastSpringJoints = SpringJointCount;
    Impl->LastSpringJointsOverBudget = SpringJointsOverBudget;
    Impl->LastStepDurationMs = StepTimer.ElapsedMs();
    // Only advancing steps move the throttle phase, so zero-dt refreshes (paused ticks, frames without a tick)
    // never change which entities a later tick evaluates.
    if (std::isfinite(DeltaSec) && DeltaSec > 0.0f) {
        ++Impl->StepsExecuted;
    }
}

void AnimationSystem::ApplyRagdollWorldPoses(
    world::World& TargetWorld,
    asset::AssetManager& Assets,
    world::EntityId Entity,
    std::span<const RagdollLimbWorldPose> LimbPoses,
    bool WaitForAssets
) {
    if (!Impl || !Entity.IsValid() || LimbPoses.empty()) {
        return;
    }
    auto* SkeletonMesh = TargetWorld.TryGet<SkeletalMeshComponent>(Entity);
    auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
    if (SkeletonMesh == nullptr || Transform == nullptr || SkeletonMesh->SkeletonAssetPath.empty()) {
        return;
    }

    Impl->PoseWorld = &TargetWorld;
    EntityAnimationRuntimeState& State = Impl->RuntimeStates[Entity.Pack64()];
    if (TargetWorld.TryGet<AnimationRuntimeComponent>(Entity) == nullptr) {
        TargetWorld.AddOrReplace<AnimationRuntimeComponent>(Entity, AnimationRuntimeComponent{});
    }
    AnimationRuntimeComponent& Run = *TargetWorld.TryGet<AnimationRuntimeComponent>(Entity);
    if (State.CachedSkeletonPath != SkeletonMesh->SkeletonAssetPath || !State.SkeletonLease.IsValid()) {
        State.CachedSkeletonPath = SkeletonMesh->SkeletonAssetPath;
        State.SkeletonLease = Assets.AdoptLease(
            WaitForAssets ? Assets.LoadSkeletonSync(SkeletonMesh->SkeletonAssetPath)
                          : Assets.RequestSkeletonAsync(SkeletonMesh->SkeletonAssetPath)
        );
    }
    if (!State.SkeletonLease.IsValid()) {
        return;
    }
    const asset::SkeletonAssetPtr SkeletonPtr = Assets.GetSkeleton(State.SkeletonLease);
    if (!SkeletonPtr || SkeletonPtr->Joints.empty()) {
        return;
    }

    const usize JointCount = SkeletonPtr->Joints.size();
    if (Run.LocalPoses.size() != JointCount) {
        InitializeBindPose(*SkeletonPtr, Run.LocalPoses);
    }
    Run.ModelSpaceMatrices.resize(JointCount, core::Mat4{1.0f});
    State.SkinningMatrices.resize(JointCount, core::Mat4{1.0f});

    // Map WorldPosition64 ragdoll limb poses into character model space relative to Transform.
    const core::Quat InverseEntityRotation = glm::inverse(Transform->Rotation);
    const core::Vec3 InverseScale{
        (std::abs(Transform->Scale.x) > 1e-4f) ? (1.0f / Transform->Scale.x) : 1.0f,
        (std::abs(Transform->Scale.y) > 1e-4f) ? (1.0f / Transform->Scale.y) : 1.0f,
        (std::abs(Transform->Scale.z) > 1e-4f) ? (1.0f / Transform->Scale.z) : 1.0f,
    };

    std::vector<u8> HasRagdollOverride(JointCount, 0u);
    std::vector<core::Mat4> OverrideModelMatrices(JointCount, core::Mat4{1.0f});
    for (const RagdollLimbWorldPose& Limb : LimbPoses) {
        if (Limb.JointIndex < 0 || std::cmp_greater_equal(Limb.JointIndex, JointCount)) {
            continue;
        }
        const auto JIndex = static_cast<usize>(Limb.JointIndex);
        const core::DVec3 RelativeWorldD = Limb.WorldPosition.OffsetFrom(Transform->Position);
        const core::Vec3 RelativeWorldF{
            static_cast<f32>(RelativeWorldD.x),
            static_cast<f32>(RelativeWorldD.y),
            static_cast<f32>(RelativeWorldD.z)
        };
        const core::Vec3 ModelPosition = (InverseEntityRotation * RelativeWorldF) * InverseScale;
        const core::Quat ModelRotation = glm::normalize(InverseEntityRotation * Limb.WorldRotation);

        HasRagdollOverride[JIndex] = 1u;
        OverrideModelMatrices[JIndex] = glm::translate(core::Mat4{1.0f}, ModelPosition) *
            glm::mat4_cast(ModelRotation) * glm::scale(core::Mat4{1.0f}, SkeletonPtr->Joints[JIndex].BindScale);
    }

    // Propagate parent-to-child so both overridden ragdoll bones AND non-ragdoll child bones
    // (fingers, jaw, twist bones) update their LocalPoses, ModelSpaceMatrices, and
    // SkinningMatrices!
    std::vector<u8> Visited(JointCount, 0u);
    auto EvaluateRagdollJoint = [&](auto&& Self, usize JIndex) -> void {
        if (Visited[JIndex] == 2u) {
            return;
        }
        if (Visited[JIndex] == 1u) {
            Visited[JIndex] = 2u;
            return;
        }
        Visited[JIndex] = 1u;
        const i32 PIndex = SkeletonPtr->Joints[JIndex].ParentIndex;
        core::Mat4 ParentModel{1.0f};
        if (PIndex >= 0 && std::cmp_less(PIndex, JointCount)) {
            Self(Self, static_cast<usize>(PIndex));
            ParentModel = Run.ModelSpaceMatrices[static_cast<usize>(PIndex)];
        }
        if (HasRagdollOverride[JIndex] != 0u) {
            Run.ModelSpaceMatrices[JIndex] = OverrideModelMatrices[JIndex];
            const core::Mat4 LocalMatrix = glm::inverse(ParentModel) * OverrideModelMatrices[JIndex];
            Run.LocalPoses[JIndex].Translation = core::Vec3{LocalMatrix[3]};
            Run.LocalPoses[JIndex].Rotation = core::ExtractRotation(LocalMatrix);
        } else {
            Run.ModelSpaceMatrices[JIndex] = ParentModel * Run.LocalPoses[JIndex].ToMatrix();
        }
        State.SkinningMatrices[JIndex] = Run.ModelSpaceMatrices[JIndex] * SkeletonPtr->Joints[JIndex].InverseBindMatrix;
        Visited[JIndex] = 2u;
    };

    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        EvaluateRagdollJoint(EvaluateRagdollJoint, JIndex);
    }

    Run.RagdollDriven = true;
    Run.BasePoses.clear();
    Run.ActiveState = LocomotionAnimationState::Ragdoll;
    Run.StateInitialized = true;
    if (auto* Animator = TargetWorld.TryGet<AnimatorComponent>(Entity)) {
        Animator->LocomotionState = LocomotionAnimationState::Ragdoll;
    }
}

std::span<const core::Mat4> AnimationSystem::FindSkinningPalette(world::EntityId Entity) const noexcept {
    if (!Impl) {
        return {};
    }
    const EntityAnimationRuntimeState* State = Impl->FindResolvedState(Entity);
    return (State != nullptr) ? std::span<const core::Mat4>(State->SkinningMatrices) : std::span<const core::Mat4>{};
}

std::span<const core::Mat4> AnimationSystem::FindModelSpaceMatrices(world::EntityId Entity) const noexcept {
    if (!Impl) {
        return {};
    }
    if (Impl->PoseWorld == nullptr || !Entity.IsValid() || !Impl->PoseWorld->IsAlive(Entity)) {
        return {};
    }
    world::World& PoseWorld = *Impl->PoseWorld;
    // Followers read their master's pose. The cached link is used when present; after ResetCaches() the
    // SkeletalMesh master reference resolves it, so callers before the next Step still see the carried pose.
    world::EntityId Owner = Entity;
    if (const auto Found = Impl->RuntimeStates.find(Entity.Pack64()); Found != Impl->RuntimeStates.end()) {
        if (Found->second.MasterPoseEntity.IsValid()) {
            Owner = Found->second.MasterPoseEntity;
        }
    } else if (
        const auto* SkeletonMesh = PoseWorld.TryGet<SkeletalMeshComponent>(Entity);
        SkeletonMesh != nullptr && SkeletonMesh->MasterPose.IsSet()
    ) {
        if (const world::EntityId MasterEntity = PoseWorld.Resolve(SkeletonMesh->MasterPose); MasterEntity.IsValid()) {
            Owner = MasterEntity;
        }
    }
    const auto* Run = PoseWorld.TryGet<AnimationRuntimeComponent>(Owner);
    return (Run != nullptr) ? std::span<const core::Mat4>(Run->ModelSpaceMatrices) : std::span<const core::Mat4>{};
}

const asset::HumanoidAvatarData* AnimationSystem::FindEntityAvatar(world::EntityId Entity) const noexcept {
    if (!Impl) {
        return nullptr;
    }
    if (const EntityAnimationRuntimeState* State = Impl->FindResolvedState(Entity); State != nullptr) {
        return State->Avatar ? State->Avatar.get() : nullptr;
    }
    // No cached entry (after ResetCaches(), before the next Step): resolve from the SkeletalMesh so runtime systems
    // that run before anim.step see the same avatar. The AssetManager avatar cache owns the returned data.
    if (Impl->PoseWorld == nullptr || Impl->PoseAssets == nullptr || !Entity.IsValid() ||
        !Impl->PoseWorld->IsAlive(Entity)) {
        return nullptr;
    }
    world::World& PoseWorld = *Impl->PoseWorld;
    world::EntityId Owner = Entity;
    if (const auto* SkeletonMesh = PoseWorld.TryGet<SkeletalMeshComponent>(Entity);
        SkeletonMesh != nullptr && SkeletonMesh->MasterPose.IsSet()) {
        if (const world::EntityId MasterEntity = PoseWorld.Resolve(SkeletonMesh->MasterPose); MasterEntity.IsValid()) {
            Owner = MasterEntity;
        }
    }
    const auto* OwnerMesh = PoseWorld.TryGet<SkeletalMeshComponent>(Owner);
    if (OwnerMesh == nullptr || OwnerMesh->SkeletonAssetPath.empty()) {
        return nullptr;
    }
    const std::string& Key =
        OwnerMesh->AvatarAssetPath.empty() ? OwnerMesh->SkeletonAssetPath : OwnerMesh->AvatarAssetPath;
    return Impl->PoseAssets->FindOrLoadAvatar(Key).get();
}

std::span<const ActiveMorphWeightEntry> AnimationSystem::FindActiveMorphWeights(world::EntityId Entity) const noexcept {
    if (!Impl) {
        return {};
    }
    const EntityAnimationRuntimeState* State = Impl->FindResolvedState(Entity);
    return (State != nullptr) ? std::span<const ActiveMorphWeightEntry>(State->ActiveMorphWeights)
                              : std::span<const ActiveMorphWeightEntry>{};
}

std::span<const ActiveMorphWeightEntry> AnimationSystem::FindPreviousMorphWeights(
    world::EntityId Entity
) const noexcept {
    if (!Impl) {
        return {};
    }
    const EntityAnimationRuntimeState* State = Impl->FindResolvedState(Entity);
    return (State != nullptr) ? std::span<const ActiveMorphWeightEntry>(State->PreviousMorphWeights)
                              : std::span<const ActiveMorphWeightEntry>{};
}

RootMotionDelta AnimationSystem::ConsumeRootMotionDelta(world::World& TargetWorld, world::EntityId Entity) noexcept {
    auto* Run = TargetWorld.TryGet<AnimationRuntimeComponent>(Entity);
    if (Run == nullptr) {
        return {};
    }
    const RootMotionDelta Copy = Run->PendingRootMotion;
    Run->PendingRootMotion = RootMotionDelta{};
    return Copy;
}

void AnimationSystem::DrainNotifyEvents(std::vector<AnimationNotifyEvent>& OutEvents) {
    OutEvents.clear();
    if (!Impl) {
        return;
    }
    OutEvents.swap(Impl->NotifyQueue);
}

nlohmann::json AnimationSystem::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::anim::AnimationSystem"},
        {"steps_executed", Impl ? Impl->StepsExecuted : 0ULL},
        {"tracked_entities", Impl ? Impl->RuntimeStates.size() : 0ULL},
        {"cached_retarget_pairs", Impl ? Impl->RigPairs.size() : 0ULL},
        {"last_evaluated_entities", Impl ? Impl->LastEvaluatedEntities : 0u},
        {"last_throttled_entities", Impl ? Impl->LastThrottledEntities : 0u},
        {"last_evaluated_joints", Impl ? Impl->LastEvaluatedJoints : 0u},
        {"pending_notifies", Impl ? Impl->NotifyQueue.size() : 0ULL},
        {"last_step_ms", Impl ? Impl->LastStepDurationMs : 0.0},
        {"spring_bones",
         {
             {"enabled", Impl ? Impl->SpringTuning.GetParams().Enabled : false},
             {"tuning_revision", Impl ? Impl->SpringTuning.GetRevision() : 0ULL},
             {"last_simulated_entities", Impl ? Impl->LastSpringEntities : 0u},
             {"last_simulated_joints", Impl ? Impl->LastSpringJoints : 0u},
             {"last_joints_over_budget", Impl ? Impl->LastSpringJointsOverBudget : 0u},
             {"sim_time_sec", Impl ? Impl->SpringSimTimeSec : 0.0},
         }},
    };
}

nlohmann::json AnimationSystem::InspectEntity(const world::World& TargetWorld, world::EntityId Entity) const {
    if (!Impl || !TargetWorld.IsAlive(Entity)) {
        return nlohmann::json{
            {"subsystem", "plana::anim::AnimationSystem"},
            {"alive", false},
        };
    }

    const EntityAnimationRuntimeState* DirectState = nullptr;
    if (const auto It = Impl->RuntimeStates.find(Entity.Pack64()); It != Impl->RuntimeStates.end()) {
        DirectState = &It->second;
    }
    const EntityAnimationRuntimeState* EffectiveState = Impl->FindResolvedState(Entity);
    // Master-pose followers report the master's carried state, like their evaluated pose.
    const world::EntityId StateEntity =
        (DirectState != nullptr && DirectState->MasterPoseEntity.IsValid() && EffectiveState != DirectState)
        ? DirectState->MasterPoseEntity
        : Entity;
    const auto* Run = TargetWorld.TryGet<AnimationRuntimeComponent>(StateEntity);

    const auto ReadEntityName = [&](world::EntityId Id) -> std::string {
        const auto* EntityName = TargetWorld.TryGet<world::NameComponent>(Id);
        return (EntityName != nullptr) ? EntityName->Name : std::string{};
    };

    nlohmann::json Out{
        {"subsystem", "plana::anim::AnimationSystem"},
        {"uuid", TargetWorld.GetUuid(Entity).ToString()},
        {"name", ReadEntityName(Entity)},
        {"has_runtime_state", EffectiveState != nullptr},
    };

    if (DirectState != nullptr && DirectState->MasterPoseEntity.IsValid()) {
        Out["master_pose_uuid"] = TargetWorld.GetUuid(DirectState->MasterPoseEntity).ToString();
        Out["master_pose_name"] = ReadEntityName(DirectState->MasterPoseEntity);
    }

    const auto* Animator = TargetWorld.TryGet<AnimatorComponent>(Entity);
    const auto* FootComponent = TargetWorld.TryGet<FootPlacementComponent>(Entity);
    const auto* LookAtComponent = TargetWorld.TryGet<LookAtIkComponent>(Entity);
    const auto* HandComponent = TargetWorld.TryGet<HandIkComponent>(Entity);

    if (EffectiveState != nullptr && Run != nullptr) {
        const f32 BlendDuration = (Animator != nullptr) ? std::max(0.0f, Animator->StateBlendDuration) : 0.0f;
        const f32 TransitionProgress =
            (BlendDuration > 1e-4f) ? std::clamp(Run->StateTransitionElapsed / BlendDuration, 0.0f, 1.0f) : 1.0f;

        Out["active_state"] = LocomotionAnimationStateToKey(Run->ActiveState);
        Out["active_custom_state"] = Run->ActiveCustomStateName;
        Out["active_clip"] = EffectiveState->LastActiveClipPath;
        Out["ragdoll_driven"] = Run->RagdollDriven;
        Out["state_local_time_sec"] = Run->StateLocalTimeSec;
        Out["transition_elapsed_sec"] = Run->StateTransitionElapsed;
        Out["transition_progress"] = TransitionProgress;
        Out["skeleton_path"] = EffectiveState->CachedSkeletonPath;
        Out["avatar_path"] = EffectiveState->CachedAvatarPath;
        Out["evaluated_joint_count"] = EffectiveState->SkinningMatrices.size();
        Out["transition_mode"] = (Animator != nullptr && Animator->TransitionMode == AnimationTransitionMode::Crossfade)
            ? "Crossfade"
            : "Inertialization";
        Out["inertialization_active"] = Run->Inertialization.Active;
        Out["locomotion"] = {
            {"left_foot_locked", Run->Locomotion.LeftFoot.Locked},
            {"right_foot_locked", Run->Locomotion.RightFoot.Locked},
            {"lean_rad", {Run->Locomotion.LeanRad.x, Run->Locomotion.LeanRad.y}},
            {"stride_ratio", Run->Locomotion.StrideRatio},
            {"velocity_mps",
             {Run->Locomotion.PreviousVelocityMps.x,
              Run->Locomotion.PreviousVelocityMps.y,
              Run->Locomotion.PreviousVelocityMps.z}},
        };
        const MotionMatchingState& Motion = Run->MotionMatching;
        Out["motion_matching"] = {
            {"database_frames", EffectiveState->MotionDatabaseFrames},
            {"active", Motion.Active},
            {"clip_index", Motion.ClipIndex},
            {"clip_time_sec", Motion.ClipTimeSec},
            {"last_cost", Motion.LastCost},
            {"jump_count", Motion.JumpCount},
            {"yaw_rate_rad_per_sec", Motion.YawRateRadPerSec},
        };
        Out["mmd_rig"] = {
            {"ik_chains_solved", EffectiveState->MmdStats.IkChainsSolved},
            {"ik_chains_disabled", EffectiveState->MmdStats.IkChainsDisabled},
            {"appends_applied", EffectiveState->MmdStats.AppendsApplied},
            {"max_ik_error_m", EffectiveState->MmdStats.MaxIkErrorM},
        };

        nlohmann::json BlendArray = nlohmann::json::array();
        const usize BlendCount =
            std::min(EffectiveState->LastBlendWeights2D.size(), EffectiveState->LastBlendClips2D.size());
        for (usize Index = 0; Index < BlendCount; ++Index) {
            BlendArray.push_back({
                {"clip", EffectiveState->LastBlendClips2D[Index]},
                {"weight", EffectiveState->LastBlendWeights2D[Index]},
            });
        }
        Out["blend_space_2d"] = std::move(BlendArray);

        if (EffectiveState->Avatar) {
            const std::span<const core::Mat4> ModelMatrices = FindModelSpaceMatrices(Entity);
            nlohmann::json MappedBones = nlohmann::json::object();
            for (usize BIndex = 0; BIndex < EffectiveState->Avatar->Bones.size(); ++BIndex) {
                const asset::HumanoidBoneMapping& Mapping = EffectiveState->Avatar->Bones[BIndex];
                if (Mapping.JointIndex >= 0) {
                    const char* VrmName = asset::HumanoidBoneIdToVrmName(static_cast<asset::HumanoidBoneId>(BIndex));
                    MappedBones[VrmName] = {
                        {"joint_index", Mapping.JointIndex},
                        {"joint_name", Mapping.JointName},
                    };
                    if (std::cmp_less(Mapping.JointIndex, ModelMatrices.size())) {
                        const core::Vec4& Position = ModelMatrices[static_cast<usize>(Mapping.JointIndex)][3];
                        MappedBones[VrmName]["model_position_m"] = {Position.x, Position.y, Position.z};
                    }
                }
            }
            Out["avatar"] = {
                {"mapped_bone_count", EffectiveState->Avatar->MappedBoneCount()},
                {"reference_hips_height_m", EffectiveState->Avatar->ReferenceHipsHeightM},
                {"total_height_m", EffectiveState->Avatar->TotalHeightM},
                {"bones", std::move(MappedBones)},
            };
        }

        nlohmann::json RetargetArray = nlohmann::json::array();
        for (const auto& [ClipKey, Slot] : EffectiveState->GraphClipLeases) {
            if (Slot.CachedRigPair) {
                RetargetArray.push_back({
                    {"clip", ClipKey},
                    {"source_skeleton", Slot.SourceSkeletonPath},
                    {"hips_height_scale", Slot.CachedRigPair->HipsHeightScale},
                    {"identity_pass_through", Slot.CachedRigPair->IsIdentityPassThrough},
                });
            }
        }
        Out["retarget_bindings"] = std::move(RetargetArray);

        nlohmann::json MorphArray = nlohmann::json::array();
        for (const ActiveMorphWeightEntry& Morph : EffectiveState->ActiveMorphWeights) {
            MorphArray.push_back({
                {"mesh", Morph.MeshLogicalPath},
                {"name", Morph.MorphTargetName},
                {"index", Morph.MorphTargetIndex},
                {"weight", Morph.Weight},
            });
        }
        Out["active_morphs"] = std::move(MorphArray);

        const auto* SpringComponent = TargetWorld.TryGet<SpringBoneComponent>(Entity);
        const SpringBoneRig& SpringRig = EffectiveState->SpringRig;
        const SpringBoneSimState& SpringSim = Run->SpringSim;
        const bool AvatarHasSprings =
            EffectiveState->Avatar != nullptr && !EffectiveState->Avatar->SpringBones.IsEmpty();
        Out["spring_bones"] = {
            {"has_component", SpringComponent != nullptr},
            {"enabled",
             SpringComponent != nullptr && SpringComponent->Enabled && Impl->SpringTuning.GetParams().Enabled &&
                 AvatarHasSprings},
            {"avatar_spring_count", AvatarHasSprings ? EffectiveState->Avatar->SpringBones.Springs.size() : 0ULL},
            {"avatar_joint_count", AvatarHasSprings ? EffectiveState->Avatar->SpringBones.TotalJointCount() : 0u},
            {"chain_count", SpringRig.ChainCount},
            {"joint_count", SpringRig.SimJoints.size()},
            {"collider_count", SpringRig.Colliders.size()},
            {"simulating", SpringSim.SimInitialized},
            {"last_substeps", SpringSim.LastSubsteps},
            {"reset_count", SpringSim.ResetCount},
            {"last_penetrations", SpringSim.LastPenetrations},
            {"last_angle_clamps", SpringSim.LastAngleClamps},
            {"last_max_angular_speed_rad_per_s", SpringSim.LastMaxAngularSpeedRadPerSec},
            {"tuning_revision", Impl->SpringTuning.GetRevision()},
        };
    }

    if (Animator != nullptr) {
        Out["upper_body_layer"] = {
            {"action", Animator->UpperBodyAction},
            {"weight", Animator->UpperBodyWeight},
            {"time_sec", Animator->UpperBodyTimeSec},
        };
    }

    const bool FootActive = FootComponent != nullptr && FootComponent->Enabled && FootComponent->Active;
    Out["ik_state"] = {
        {"foot_placement_active", FootActive},
        {"foot_ik_weight", FootActive ? FootComponent->Weight : 0.0f},
        {"pelvis_height_offset_m", (FootComponent != nullptr) ? FootComponent->PelvisHeightOffsetM : 0.0f},
        {"look_at_enabled", LookAtComponent != nullptr && LookAtComponent->Enabled},
        {"look_at_weight", (LookAtComponent != nullptr) ? LookAtComponent->Weight : 0.0f},
        {"hand_ik_enabled", HandComponent != nullptr && HandComponent->Enabled},
        {"hand_ik_weight", (HandComponent != nullptr) ? HandComponent->Weight : 0.0f},
    };

    return Out;
}

}  // namespace plana::anim
