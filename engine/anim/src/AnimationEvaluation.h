#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>

#include "plana/anim/AnimationEngine.h"
#include "plana/anim/ClipChannels.h"
#include "plana/anim/LocomotionAdjustment.h"
#include "plana/anim/MmdRigSolver.h"
#include "plana/anim/MotionMatching.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/core/Timer.h"

namespace plana::anim {

struct ResolvedClipRef {
    asset::AnimationAssetPtr Clip;
    asset::SkeletonAssetPtr SourceSkeleton;
    RetargetRigPairPtr RigPair;
    bool LoadFailed = false;
};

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
};

struct EvaluateSampleInput {
    ResolvedClipRef Ref;
    core::Vec2 VelocityLocal{0.0f, 0.0f};
    f32 PlaybackScale = 1.0f;
};

struct ResolvedStateClips {
    const AnimationStateClipDescription* Settings = nullptr;
    ResolvedClipRef Clip;
    ResolvedClipRef AirClip;
    ResolvedClipRef LandClip;
    std::vector<ResolvedClipRef> MovingClips;
    std::vector<ResolvedClipRef> MovingAirClips;
    std::vector<ResolvedClipRef> MovingLandClips;
};

struct ResolvedUpperBodyClip {
    const AnimationUpperLayerDescription* Settings = nullptr;
    ResolvedClipRef Clip;
};

// The clips of one graph for one skeleton. All entities that play the graph on that skeleton share them, and the first
// one in a tick brings them up to date.
struct ResolvedGraphClips {
    std::shared_ptr<const AnimationGraph> Graph;
    asset::SkeletonAssetPtr Skeleton;
    asset::HumanoidAvatarPtr Avatar;
    u64 ResolvedInStep = 0;

    std::unordered_map<std::string, ClipLeaseSlot> Leases;
    std::vector<EvaluateSampleInput> LocomotionSamples;
    std::unordered_map<core::StringId, ResolvedStateClips, core::StringIdHasher> StateClips;
    std::unordered_map<core::StringId, ResolvedUpperBodyClip, core::StringIdHasher> UpperBodyClips;
    std::vector<ResolvedClipRef> TurnAroundClips;  // empty until all are loaded
    std::vector<ResolvedClipRef> MotionClips;
    std::shared_ptr<const MotionDatabase> Motion;  // null until all motion clips are loaded
};

struct EntityAnimationCache {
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
    asset::HumanoidAvatarPtr Avatar;

    world::EntityId LeaderEntity{};
    ClipLeaseSlot PlayerClipLease{};
    ClipLeaseSlot OverrideClipLease{};
    ClipLeaseSlot UpperBodyClipLease{};
    std::shared_ptr<ResolvedGraphClips> GraphClips;

    std::vector<f32> LastBlendWeights2D;
    std::vector<std::string> LastBlendClips2D;

    std::vector<ActiveMorphWeightEntry> ClipMorphs;
    std::vector<AnimationNotifyMessage> LocalNotifies;

    SpringBoneRig SpringRig;
    asset::HumanoidAvatarPtr SpringRigAvatar;
    asset::SkeletonAssetPtr SpringRigSkeleton;
    u32 SpringRigMaxJoints = 0;

    MmdSolveStats MmdStats{};
};

[[nodiscard]] inline const LocomotionInputRuntimeComponent& LocomotionInputOr(
    const LocomotionInputRuntimeComponent* Input
) {
    static const LocomotionInputRuntimeComponent Standing{};
    return Input != nullptr ? *Input : Standing;
}

inline const AnimationStateClipDescription DefaultStateClip{};
inline const AnimationUpperLayerDescription DefaultUpperLayer{};

struct EvaluationWorkItem {
    world::EntityId Entity{};
    f32 EffectiveDeltaSec = 0.0f;
    const SkinnedMeshComponent* SkeletonMesh = nullptr;
    const AnimatorComponent* Animator = nullptr;
    const AnimationClipPlayerComponent* ClipPlayer = nullptr;
    const AnimationGraphPlayerComponent* GraphPlayer = nullptr;
    const FootPlacementComponent* FootComponent = nullptr;
    const FootPlacementRuntimeComponent* FootRun = nullptr;
    const LocomotionInputRuntimeComponent* Input = nullptr;
    const FootLockComponent* FootLock = nullptr;
    const LocomotionLeanComponent* Lean = nullptr;
    const StrideWarpingComponent* StrideWarping = nullptr;
    const LandingAbsorptionComponent* Landing = nullptr;
    const CrouchPoseComponent* Crouch = nullptr;
    bool HasRootOffset = false;
    core::Vec3 RootOffsetModelM{0.0f, 0.0f, 0.0f};
    f32 RootYawOffsetRad = 0.0f;
    const LookAtIkComponent* LookAtComponent = nullptr;
    const HandIkComponent* HandComponent = nullptr;
    const ExpressionComponent* Expression = nullptr;
    bool ExternalDrive = false;
    core::WorldPosition64 EntityWorldPosition{0.0, 0.0, 0.0};
    core::Quat EntityWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 EntityWorldScale{1.0f, 1.0f, 1.0f};
    u32 EntityTeleportSerial = 0;

    EntityAnimationCache* State = nullptr;
    AnimatorRuntimeComponent* Carried = nullptr;
    SkinnedMeshRuntimeComponent* MeshRun = nullptr;
    asset::SkeletonAssetPtr Skeleton;
    std::shared_ptr<const AnimationGraph> Graph;

    // Entries of Graph, or the defaults when no entry applies.
    const AnimationStateClipDescription* StateSettings = &DefaultStateClip;
    const AnimationStateClipDescription* LandingSettings = &DefaultStateClip;
    const AnimationUpperLayerDescription* UpperLayerSettings = &DefaultUpperLayer;

    ResolvedClipRef PlayerClip{};

    std::span<const EvaluateSampleInput> GraphSamples2D;
    ResolvedClipRef ActiveStateClip{};
    std::span<const ResolvedClipRef> MovingStateClips;
    ResolvedClipRef AirStateClip{};
    std::span<const ResolvedClipRef> MovingAirClips;
    ResolvedClipRef LandClip{};
    std::span<const ResolvedClipRef> MovingLandClips;
    bool PendingClipTransition = false;

    std::span<const ResolvedClipRef> MotionClips;
    std::shared_ptr<const MotionDatabase> MotionDatabasePtr;
    const MotionMatchingDescription* MotionSettings = nullptr;
    std::span<const ResolvedClipRef> TurnAroundClips;

    ResolvedClipRef UpperLayerClip{};

    const SpringBoneComponent* SpringComponent = nullptr;
    SpringBoneRuntimeComponent* SpringRun = nullptr;
    const SpringBoneTuningParams* SpringTuning = nullptr;
    f32 TickDeltaSec = 0.0f;
    f64 SpringSimTimeSec = 0.0;

    bool Gone = false;
    bool HoldRagdollPose = false;
    bool AnimatedPose = false;
    bool MatricesCurrent = false;
    f32 PlaybackDeltaSec = 0.0f;
    f32 PreviousGlobalTime = 0.0f;
};

[[nodiscard]] inline const std::vector<JointLocalTransform>& TransitionSourcePose(
    const AnimatorRuntimeComponent& Run,
    const SkinnedMeshRuntimeComponent& MeshRun
) noexcept {
    return Run.BasePoses.empty() ? MeshRun.LocalPoses : Run.BasePoses;
}

[[nodiscard]] inline bool IsStanding(const EvaluateSampleInput& Sample) noexcept {
    return glm::length(Sample.VelocityLocal) <= 0.1f;
}

// A looping clip shows the same pose a whole number of clip lengths earlier, where an f32 still holds each tick
// exactly.
[[nodiscard]] f32 KeepLoopTimePrecise(f32 TimeSec, f32 ClipDurationSec) noexcept;

// Forgets the motion of the character on its feet: a ragdoll moves it another way.
void ResetGroundedMotion(AnimatorRuntimeComponent& Run);

[[nodiscard]] AnimationWorkerScratch& WorkerScratch() noexcept;
[[nodiscard]] MmdSolveScratch& MmdWorkerScratch() noexcept;
[[nodiscard]] std::vector<u8>& MmdIkEnabledScratch() noexcept;

template <typename T>
[[nodiscard]] bool SameOwner(const std::weak_ptr<T>& Cached, const std::shared_ptr<T>& Current) noexcept {
    return !Cached.owner_before(Current) && !Current.owner_before(Cached);
}

void InitializeBindPose(const asset::SkeletonAssetData& Skeleton, std::vector<JointLocalTransform>& OutLocalPoses);

[[nodiscard]] bool DidPhaseCrossThreshold(f32 PreviousPhase, f32 CurrentPhase, f32 TriggerPhase) noexcept;

void AccumulateMorphWeight(
    std::vector<ActiveMorphWeightEntry>& List,
    std::string_view MeshPath,
    std::string_view MorphName,
    i32 MorphIndex,
    f32 Weight
);

void SampleResolvedClip(
    const asset::SkeletonAssetData& TargetSkeleton,
    const ResolvedClipRef& Ref,
    f32 TimeSec,
    bool Looping,
    std::vector<JointLocalTransform>& OutPose,
    AnimationWorkerScratch& Scratch,
    std::vector<ActiveMorphWeightEntry>* OptionalOutMorphs = nullptr
);

core::Vec3 ExtractHipsTranslationFromPose(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsJointIndex,
    std::span<const JointLocalTransform> Pose
);

void EvaluateJointParentChain(
    const asset::SkeletonAssetData& Skeleton,
    usize TargetIndex,
    std::span<const JointLocalTransform> Pose,
    core::Quat& OutParentModelRotation,
    core::Vec3& OutParentModelScale
) noexcept;

core::Vec3 ModelDeltaToJointLocalDelta(
    const asset::SkeletonAssetData& Skeleton,
    usize TargetIndex,
    std::span<const JointLocalTransform> Pose,
    const core::Vec3& ModelDelta
) noexcept;

core::Vec3 ExtractHipsBindModelPosition(const asset::SkeletonAssetData& Skeleton, usize TargetIndex) noexcept;

f32 ExtractHipsYawFromPose(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsJointIndex,
    const core::Quat& HipsTPoseModelRotation,
    std::span<const JointLocalTransform> Pose
) noexcept;

f32 StateStartSec(const EvaluationWorkItem& Item);

void StepPoseBack(
    std::span<const JointLocalTransform> Now,
    std::span<const JointLocalTransform> Before,
    std::span<const JointLocalTransform> Shown,
    std::vector<JointLocalTransform>& OutPrevious
);

void BlendAirPose(EvaluationWorkItem& Item);

struct AirPoseSample {
    f32 Weight = 0.0f;
    f32 ClipShare = 0.0f;
};
[[nodiscard]] AirPoseSample SampleAirPose(
    f32 SinceAirStartSec,
    f32 AirBlendSec,
    f32 VerticalSpeedMps,
    f32 AirRiseSpeedMps,
    f32 AirFallSpeedMps
) noexcept;

[[nodiscard]] std::optional<f32> LandPoseWeight(f32 LandingTimeSec, f32 ClipDurationSec, f32 LandBlendOutSec) noexcept;

void ExcludeTurnClips(
    std::span<const std::string> Clips,
    std::span<const std::string> ExcludedClips,
    std::vector<u8>& OutExcluded
);

[[nodiscard]] bool TrajectoryTurns(const MotionTrajectoryQuery& Trajectory, f32 MinTurnDeg) noexcept;

void BlendLandPose(EvaluationWorkItem& Item);

i32 ChooseMovingStateClip(const EvaluationWorkItem& Item, f32 StartSec, f32 PlaybackDeltaSec);

void MatchPhaseToShownPose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec, bool Standing = false);

void UpdateTurnAround(EvaluationWorkItem& Item, f32 PlaybackDeltaSec);

void UpdateGroundedSource(EvaluationWorkItem& Item, f32 PlaybackDeltaSec);

[[nodiscard]] bool UsesMotionMatching(const EvaluationWorkItem& Item) noexcept;

void PredictLocomotionTrajectory(EvaluationWorkItem& Item);

void SearchMotionMatching(EvaluationWorkItem& Item);

// The clip span one tick played, for a clip whose hips motion moves the entity.
struct RootMotionSpan {
    ResolvedClipRef Clip;
    f32 PreviousTimeSec = 0.0f;
    f32 CurrentTimeSec = 0.0f;
    bool Looping = false;
};

[[nodiscard]] std::optional<RootMotionSpan> SampleAnimationGraphPose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec);

void ExtractRootMotion(EvaluationWorkItem& Item, const RootMotionSpan& Span, f32 PlaybackDeltaSec);

void ApplyUpperBodyLayer(EvaluationWorkItem& Item, f32 PlaybackDeltaSec);

void ApplyLocomotionAdjustments(EvaluationWorkItem& Item);

void ApplyLookAtAndHandIk(EvaluationWorkItem& Item);

void RunStateStage(EvaluationWorkItem& Item);
void RunPoseStage(EvaluationWorkItem& Item);
void RunAdjustStage(EvaluationWorkItem& Item);
void RunSpringBoneStage(EvaluationWorkItem& Item);
void RunFinishStage(EvaluationWorkItem& Item);

[[nodiscard]] core::StringId GraphStateKey(LocomotionAnimationState State, core::StringId CustomStateName) noexcept;

void CacheHumanoidJointIndices(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData* Avatar,
    CachedHumanoidJoints& Out
);

}  // namespace plana::anim
