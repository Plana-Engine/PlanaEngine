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

#include "plana/anim/AnimationCacheRuntimeComponent.h"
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

    [[nodiscard]] bool IsRetargeted() const noexcept {
        return Clip != nullptr && RigPair != nullptr && !RigPair->IsIdentityPassThrough && SourceSkeleton != nullptr;
    }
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
    bool ResolvedThisTick = false;

    std::unordered_map<std::string, ClipLeaseSlot> Leases;
    std::vector<EvaluateSampleInput> LocomotionSamples;
    std::unordered_map<core::StringId, ResolvedStateClips, core::StringIdHasher> StateClips;
    std::unordered_map<core::StringId, ResolvedUpperBodyClip, core::StringIdHasher> UpperBodyClips;
    std::vector<ResolvedClipRef> TurnAroundClips;  // empty until all are loaded
    std::vector<ResolvedClipRef> MotionClips;
    std::shared_ptr<const MotionDatabase> Motion;  // null until all motion clips are loaded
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
    f32 SinceLastEvaluationSec = 0.0f;
    bool HeldByTools = false;
    const SkinnedMeshComponent* SkeletonMesh = nullptr;
    const AnimatorComponent* Animator = nullptr;
    const AnimationClipPlayerComponent* ClipPlayer = nullptr;
    const AnimationGraphPlayerComponent* GraphPlayer = nullptr;
    bool CorrectsPose = false;
    const FootPlacementRuntimeComponent* FootRun = nullptr;
    const LocomotionInputRuntimeComponent* Input = nullptr;
    bool HasRootOffset = false;
    core::Vec3 RootOffsetModelM{0.0f, 0.0f, 0.0f};
    f32 RootYawOffsetRad = 0.0f;
    const LookAtIkComponent* LookAtComponent = nullptr;
    const HandIkComponent* HandComponent = nullptr;
    const ExpressionComponent* Expression = nullptr;
    bool ExternalDrive = false;
    core::WorldPosition64 EntityWorldPosition{0.0, 0.0, 0.0};
    // EntityWorldPosition less the way moving ground carried the entity. The entity's own motion is a difference of
    // this one: its speed, its steps and where its feet stand.
    core::WorldPosition64 PositionOnGround{0.0, 0.0, 0.0};
    core::Quat EntityWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 EntityWorldScale{1.0f, 1.0f, 1.0f};
    u32 EntityTeleportSerial = 0;

    AnimationCacheRuntimeComponent* Cache = nullptr;
    AnimatorRuntimeComponent* Run = nullptr;
    SkinnedMeshRuntimeComponent* MeshRun = nullptr;
    asset::SkeletonAssetPtr Skeleton;
    std::shared_ptr<const AnimationGraph> Graph;

    // Entries of Graph, or the defaults when no entry applies.
    const AnimationStateClipDescription* StateSettings = &DefaultStateClip;
    const AnimationStateClipDescription* LandingStateSettings = &DefaultStateClip;
    const AnimationUpperLayerDescription* UpperLayerSettings = &DefaultUpperLayer;

    ResolvedClipRef PlayerClip{};

    std::span<const EvaluateSampleInput> GraphSamples2D;
    ResolvedClipRef ActiveStateClip{};
    std::span<const ResolvedClipRef> MovingStateClips;
    ResolvedClipRef AirStateClip{};
    std::span<const ResolvedClipRef> MovingAirClips;
    ResolvedClipRef LandClip{};
    std::span<const ResolvedClipRef> MovingLandClips;

    std::span<const ResolvedClipRef> MotionClips;
    std::shared_ptr<const MotionDatabase> MotionDatabasePtr;
    const MotionMatchingDescription* MotionSettings = nullptr;
    std::span<const ResolvedClipRef> TurnAroundClips;

    ResolvedClipRef UpperLayerClip{};

    const SpringBoneComponent* SpringComponent = nullptr;
    SpringBoneRuntimeComponent* SpringRun = nullptr;
    const SpringBoneTuningParams* SpringTuning = nullptr;
    f32 SpringTickSec = 0.0f;
    f64 SpringSimTimeSec = 0.0;

    bool Gone = false;
    bool HoldRagdollPose = false;
    bool AnimatedPose = false;
    bool MatricesCurrent = false;
    f32 PlaybackDeltaSec = 0.0f;
    f32 PreviousTimeSec = 0.0f;
};

[[nodiscard]] inline const std::vector<JointLocalTransform>& LastBasePose(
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

core::Vec3 BindModelPosition(const asset::SkeletonAssetData& Skeleton, usize TargetIndex) noexcept;

// Thigh to knee to ankle in the bind pose.
std::optional<f32> MeasureLegLength(const asset::SkeletonAssetData& Skeleton, i32 Thigh, i32 Calf, i32 Foot) noexcept;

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

struct AirPoseBlend {
    f32 Weight = 0.0f;
    f32 NormalizedClipTime = 0.0f;
};
[[nodiscard]] AirPoseBlend ComputeAirPoseBlend(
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

void UpdateSteadyGaitBlend(EvaluationWorkItem& Item, f32 PlaybackDeltaSec);

[[nodiscard]] bool HasGroundedMotionDatabase(const EvaluationWorkItem& Item) noexcept;
[[nodiscard]] bool PlaysStateClip(const EvaluationWorkItem& Item) noexcept;
[[nodiscard]] bool JumpsBetweenMotions(const EvaluationWorkItem& Item, f32 PlaybackDeltaSec) noexcept;
void BeginMotionJumpInertialization(EvaluationWorkItem& Item, f32 PlaybackDeltaSec);

void PredictLocomotionTrajectory(EvaluationWorkItem& Item);

// The motion below a landing clip was chosen for the pose at touchdown and shows only from here on.
[[nodiscard]] bool LandClipStartsToFade(const EvaluationWorkItem& Item);

void AdvanceMotionMatching(EvaluationWorkItem& Item);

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
