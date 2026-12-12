#pragma once

// Internal to plana_anim: the per-entity evaluation state and work item AnimationEngine hands to its workers, and the
// pose steps the evaluation files share. A tick runs the AnimationStage systems in order (AnimationEngine.h); the
// per-character steps of each stage are the Run*Stage functions (PoseEvaluation.cpp):
//   PoseSampling.cpp    clip sampling, bind pose, joint-space helpers
//   LocomotionPose.cpp  AnimationGraph base pose: blend space, motion matching, turn-around, state clips
//   PoseAdjustment.cpp  root motion, upper-body layer, locomotion adjustments, look-at and hand IK
//   PoseEvaluation.cpp  the stages' per-entity steps: state transition, pose, adjustments, SpringBone, morphs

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
    asset::HumanoidAvatarPtr CachedTargetAvatar;
    RetargetRigPairPtr CachedRigPair;
};

// A rig pair depends on both skeletons and both avatars' bone mappings. An avatar whose mapping changes is a new
// object, so avatars are compared by identity; the key holds them, so an address is never reused while its pair lives.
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

// Per-entity rebuildable caches of AnimationEngine (asset leases, joint indices, SpringBone rig, scratch,
// last-evaluation telemetry). Everything the next evaluation reads back lives in the entity's AnimatorRuntimeComponent
// and what other modules read in its SkinnedMeshRuntimeComponent, so dropping this table (ResetState) never changes
// the result.
struct EntityAnimationCache {
    // This tick's evaluation copies of the Animator and the clip player that plays the timeline clip while an external
    // clock drives it (AnimationExternalDriveRequest): rebuilt every tick, so evaluation never writes the authored
    // fields.
    AnimatorComponent DrivenAnimator;
    AnimationClipPlayerComponent DrivenClipPlayer;

    std::string LastActiveClipPath;

    // Cached clip-start (t = 0) Hips yaw for the active Root Motion clip, so the per-tick yaw lock and
    // translation re-basing never re-sample the clip start pose. Keyed by weak ownership (immune to a
    // reloaded asset reusing a freed address) and invalidated whenever the Hips joint / T-pose is re-resolved.
    std::weak_ptr<const asset::AnimationAssetData> RootYawBaseClip;
    std::weak_ptr<const RetargetRigPair> RootYawBaseRigPair;
    bool RootYawBaseValid = false;
    f32 RootYawBaseRad = 0.0f;

    CachedHumanoidJoints Joints{};
    core::SkeletonPath CachedSkeletonPath;
    std::string CachedAvatarPath;
    asset::SkeletonLease SkeletonLease;
    asset::HumanoidAvatarPtr Avatar;

    world::EntityId LeaderEntity{};
    ClipLeaseSlot PlayerClipLease{};
    ClipLeaseSlot OverrideClipLease{};
    // Animator profile name already reported as missing from the animation graph (warn once per name).
    std::string ReportedMissingProfile;
    std::unordered_map<std::string, ClipLeaseSlot> GraphClipLeases;

    std::vector<f32> LastBlendWeights2D;
    std::vector<std::string> LastBlendClips2D;
    // Searchable frames of the motion matching database in use (0 = off or still loading).
    u32 MotionDatabaseFrames = 0;

    // Morph keys of the clips sampled this tick (pose stage), merged with the Expression presets in the finish stage.
    std::vector<ActiveMorphWeightEntry> ClipMorphs;
    std::vector<AnimationNotifyMessage> LocalNotifies;

    // SpringBone rig (rebuilt when avatar / skeleton / budget change); the Verlet state is in
    // AnimatorRuntimeComponent.
    SpringBoneRig SpringRig;
    asset::HumanoidAvatarPtr SpringRigAvatar;
    asset::SkeletonAssetPtr SpringRigSkeleton;
    u32 SpringRigMaxJoints = 0;

    // Last MMD rig evaluation (append bones + IK) of a PMX-converted skeleton.
    MmdSolveStats MmdStats{};
};

struct EvaluateSampleInput {
    ResolvedClipRef Ref;
    core::Vec2 VelocityLocal{0.0f, 0.0f};
    f32 PlaybackScale = 1.0f;
};

// An entity's locomotion input, or standing still and Grounded before runtime.humanoid_post_physics first wrote it.
[[nodiscard]] inline const LocomotionInputRuntimeComponent& LocomotionInputOr(
    const LocomotionInputRuntimeComponent* Input
) {
    static const LocomotionInputRuntimeComponent Standing{};
    return Input != nullptr ? *Input : Standing;
}

struct EvaluationWorkItem {
    world::EntityId Entity{};
    f32 EffectiveDeltaSec = 0.0f;
    const SkinnedMeshComponent* SkeletonMesh = nullptr;
    const AnimatorComponent* Animator = nullptr;
    // What the Animator plays: at most one of the two (neither = the bind pose).
    const AnimationClipPlayerComponent* ClipPlayer = nullptr;
    const AnimationGraphPlayerComponent* GraphPlayer = nullptr;
    const FootPlacementComponent* FootComponent = nullptr;
    // What the runtime foot probe solved last; null until it ran (then foot placement is off this tick).
    const FootPlacementRuntimeComponent* FootRun = nullptr;
    // How the character's physics leaves it (posture, movement); LocomotionInputOr's default until runtime first wrote
    // it.
    const LocomotionInputRuntimeComponent* Input = nullptr;
    const FootLockComponent* FootLock = nullptr;
    const LocomotionLeanComponent* Lean = nullptr;
    const StrideWarpingComponent* StrideWarping = nullptr;
    const LandingAbsorptionComponent* Landing = nullptr;
    const CrouchPoseComponent* Crouch = nullptr;
    // Motion matching root follow this tick: the shown root's offset from the capsule (model frame) and its turn.
    bool HasRootOffset = false;
    core::Vec3 RootOffsetModelM{0.0f, 0.0f, 0.0f};
    f32 RootYawOffsetRad = 0.0f;
    const LookAtIkComponent* LookAtComponent = nullptr;
    const HandIkComponent* HandComponent = nullptr;
    const ExpressionComponent* Expression = nullptr;
    // An external clock drives the clip this tick: auto blink pauses (the clip's morph keys own the face).
    bool ExternalDrive = false;
    core::WorldPosition64 EntityWorldPosition{0.0, 0.0, 0.0};
    core::Quat EntityWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 EntityWorldScale{1.0f, 1.0f, 1.0f};
    // TransformComponent::TeleportSerial: bumped when the entity jumped to a new place.
    u32 EntityTeleportSerial = 0;

    // The component pointers above and below (Carried, MeshRun, SpringComponent, SpringRun) are bound again at the
    // start of every stage (BindWorkItem): another system may add or remove components between two stages. Valid only
    // while that stage runs.
    EntityAnimationCache* State = nullptr;
    AnimatorRuntimeComponent* Carried = nullptr;
    SkinnedMeshRuntimeComponent* MeshRun = nullptr;
    asset::SkeletonAssetPtr Skeleton;
    const AnimationGraphProfile* GraphProfile = nullptr;

    // The clip of the AnimationClipPlayer (or of the external drive).
    ResolvedClipRef PlayerClip{};

    std::vector<EvaluateSampleInput> GraphSamples2D;
    ResolvedClipRef ActiveStateClip{};
    std::vector<ResolvedClipRef> MovingStateClips;
    f32 MovingStateSpeedMps = 0.0f;
    f32 FallStartSec = 0.0f;
    // Air pose of the Jumping state (AnimationStateClipDescription::AirClipPath): the clip shown, sampled by vertical
    // speed; MovingAirClips pairs with MovingStateClips.
    ResolvedClipRef AirStateClip{};
    std::vector<ResolvedClipRef> MovingAirClips;
    f32 AirStartSec = 0.0f;
    f32 AirBlendSec = 0.1f;
    f32 AirRiseSpeedMps = 5.0f;
    f32 AirFallSpeedMps = 6.0f;
    // Landing clips of the Jumping state (AnimationStateClipDescription::LandClipPath), resolved in every state.
    ResolvedClipRef LandClip{};
    std::vector<ResolvedClipRef> MovingLandClips;
    f32 LandContactSec = 0.0f;
    f32 LandBlendOutSec = 0.2f;
    // A clip switch decided while sampling the pose (a motion matching jump; its poses in AnimationWorkerScratch's
    // Transition*): BlendStateTransition begins it once the pose below the transition, layers included, is complete,
    // the one place every transition starts from.
    bool PendingClipTransition = false;
    bool ActiveStateLooping = false;
    bool ActiveStateExtractsRootMotion = false;
    std::string ActiveStateOnFinish;

    // Motion matching of the Grounded state (null database = off or still loading: the 2D blend space plays).
    std::vector<ResolvedClipRef> MotionClips;
    std::shared_ptr<const MotionDatabase> MotionDatabasePtr;
    const MotionMatchingDescription* MotionSettings = nullptr;
    // Turn-around clips; empty until every one is loaded.
    std::vector<ResolvedClipRef> TurnAroundClips;

    ResolvedClipRef UpperLayerClip{};
    bool UpperLayerAdditive = false;
    bool UpperLayerLooping = true;
    f32 UpperSpineFeather = 0.45f;
    f32 UpperChestFeather = 0.85f;

    // SpringBone secondary physics (nullptr SpringComponent = not simulated this evaluation).
    const SpringBoneComponent* SpringComponent = nullptr;
    SpringBoneRuntimeComponent* SpringRun = nullptr;
    const SpringBoneTuningParams* SpringTuning = nullptr;
    f32 TickDeltaSec = 0.0f;
    f64 SpringSimTimeSec = 0.0;

    // Handed from one stage to the next within a tick.
    // The entity was despawned (or lost its animation components) since the prepare stage: later stages skip it.
    bool Gone = false;
    // A settled ragdoll owns the joint matrices (ApplyRagdollWorldPoses): no stage poses the skeleton.
    bool HoldRagdollPose = false;
    // The Animator poses the skeleton this tick (not the bind pose or a ragdoll): the adjust stage runs on it.
    bool AnimatedPose = false;
    // MeshRun->ModelSpaceMatrices and the skinning matrices match MeshRun->LocalPoses (the finish stage computes them
    // when the adjust stage did not run).
    bool MatricesCurrent = false;
    // Animator clock of this tick (state stage): the delta it advanced by and the clip time and cycle phase before.
    f32 SafeDeltaSec = 0.0f;
    f32 PreviousGlobalTime = 0.0f;
    f32 PreviousNormalizedPhase = 0.0f;
};

// The pose a state transition starts from: the last tick's base pose before its adjustments, or the shown pose when
// there is none (a ragdoll drove it).
[[nodiscard]] inline const std::vector<JointLocalTransform>& TransitionSourcePose(
    const AnimatorRuntimeComponent& Run,
    const SkinnedMeshRuntimeComponent& MeshRun
) noexcept {
    return Run.BasePoses.empty() ? MeshRun.LocalPoses : Run.BasePoses;
}

// This worker thread's scratch (defined in PoseSampling.cpp). Functions, not extern thread_local variables: a
// thread_local shared across translation units goes through compiler-generated TLS wrappers that UBSan reports as
// null member access.
[[nodiscard]] AnimationWorkerScratch& WorkerScratch() noexcept;
[[nodiscard]] MmdSolveScratch& MmdWorkerScratch() noexcept;
// Per-chain IK on / off of the evaluated clip (empty = every chain on).
[[nodiscard]] std::vector<u8>& MmdIkEnabledScratch() noexcept;

// True when both refer to the same shared object (or are both empty); never compares raw addresses.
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

// Extracts pitch-invariant horizontal yaw (rad) of Hips in canonical character space using the
// lateral (core::Axis::Right) axis so full 360-degree forward/backward somersaults never trigger 180-deg yaw flips.
f32 ExtractHipsYawFromPose(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsJointIndex,
    const core::Quat& HipsTPoseModelRotation,
    std::span<const JointLocalTransform> Pose
) noexcept;

// On the tick a state starts: where its clip starts. A character already on the way down skips the take-off.
f32 StateStartSec(const EvaluationWorkItem& Item);

// Pose one tick back from Shown: Shown moved by a clip's own step from Before to Now, backwards (Shown is where the
// clip at Now puts it; OutPrevious where the clip at Before would have).
void StepPoseBack(
    std::span<const JointLocalTransform> Now,
    std::span<const JointLocalTransform> Before,
    std::span<const JointLocalTransform> Shown,
    std::vector<JointLocalTransform>& OutPrevious
);

// Blends the active state's air pose over the state clip's pose (AnimationStateClipDescription::AirClipPath).
void BlendAirPose(EvaluationWorkItem& Item, f32 SafeDeltaSec);

// The air pose of a state AirStartSec in: Weight fades in over AirBlendSec; ClipShare (0 = start of the air clip, 1 =
// its end) runs from rising at AirRiseSpeedMps to falling at AirFallSpeedMps.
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

// Weight of the landing clip LandingTimeSec into it (fading out over its last LandBlendOutSec); none before the
// landing (a negative time) or once it has faded out.
[[nodiscard]] std::optional<f32> LandPoseWeight(f32 LandingTimeSec, f32 ClipDurationSec, f32 LandBlendOutSec) noexcept;

// Per clip of Clips (MotionGaitQuery::ExcludedSources): 1 when it is one of ExcludedClips.
void ExcludeTurnClips(
    std::span<const std::string> Clips,
    std::span<const std::string> ExcludedClips,
    std::vector<u8>& OutExcluded
);

// Whether the predicted path turns MinTurnDeg or more away from the facing now (core::YawForwardXz(0) in the
// trajectory's frame): its last travel direction or one of its predicted facings.
[[nodiscard]] bool TrajectoryTurns(const MotionTrajectoryQuery& Trajectory, f32 MinTurnDeg) noexcept;

// Plays the Jumping state's landing clip over the Grounded pose after touchdown (AnimationStateClipDescription).
void BlendLandPose(EvaluationWorkItem& Item, f32 SafeDeltaSec);

// On the tick a state starts: the moving clip whose first pose continues the feet shown, or -1 for the normal clip.
i32 ChooseMovingStateClip(const EvaluationWorkItem& Item, f32 StartSec, f32 SafeDeltaSec);

// The walk cycle phase whose feet continue the last pose of a finished turn or jump. With Standing, only where the
// feet are counts: the character starts to walk with one foot planted and the other passing it.
void MatchPhaseToShownPose(EvaluationWorkItem& Item, f32 SafeDeltaSec, bool Standing = false);

// Starts, advances and ends the turn-around clip; runs before the pose is sampled, so a change can snapshot the
// pose last shown for the inertialized transition.
void UpdateTurnAround(EvaluationWorkItem& Item, f32 SafeDeltaSec);

// Hybrid profiles (MotionMatchingDescription::SteadyGaitBlend): picks the Grounded source of this tick from the path
// predicted last tick, the blend space for a steady gait and motion matching otherwise; a switch snapshots the pose
// last shown for the inertialized transition. Runs before the pose is sampled.
void UpdateGroundedSource(EvaluationWorkItem& Item, f32 SafeDeltaSec);

// An AnimationGraph Animator standing on the ground whose profile's motion matching database is ready: its path is
// predicted, and motion matching plays unless a hybrid profile's blend space plays a steady gait.
[[nodiscard]] bool UsesMotionMatching(const EvaluationWorkItem& Item) noexcept;

// Trajectory stage: predicts the path of a character that uses motion matching (AnimatorRuntimeComponent::Trajectory).
void PredictLocomotionTrajectory(EvaluationWorkItem& Item);

// Motion matching stage: advances the playing clip, searches the database every SearchIntervalSec (or when the clip
// runs out of searchable frames) and decides a jump to a cheaper frame; the pose stage plays it.
void SearchMotionMatching(EvaluationWorkItem& Item);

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
);

// Extracts root motion translation + yaw deltas on Hips and locks the horizontal offset out of the visual pose.
void ExtractRootMotion(
    EvaluationWorkItem& Item,
    f32 SafeDeltaSec,
    ResolvedClipRef& RootMotionClipRef,
    f32& RootPreviousEvaluationTime,
    f32& RootCurrentEvaluationTime,
    bool& RootLooping
);

// Upper-body masked or additive layer blend (e.g. waving / aiming / hit recoil while moving), including
// automatic action-change reset and one-shot completion.
void ApplyUpperBodyLayer(EvaluationWorkItem& Item, f32 SafeDeltaSec);

// Locomotion adjustments on top of the animated pose, in this order: lean, ground tracking, pelvis height, crouch,
// landing absorption, stride warping, foot placement IK, foot lock. Each step runs only when its component is enabled.
// Runs as the adjust stage (RunAdjustStage).
void ApplyLocomotionAdjustments(EvaluationWorkItem& Item);

// Look-At IK (LookAtIkComponent) and generic 2-bone hand IK (HandIkComponent).
void ApplyLookAtAndHandIk(EvaluationWorkItem& Item);

// One entity's part of each stage after the prepare stage, on a worker thread (AnimationStage):
// state: clocks, state machine (target state -> active state, transition snapshot), turn-around;
// trajectory, motion_matching: PredictLocomotionTrajectory, SearchMotionMatching;
// pose: the base pose (clip, graph or motion matching, root motion, transition, upper-body layer, MMD rig);
// adjust: locomotion adjustments, look-at and hand IK;
// spring_bone: joint matrices (when adjust did not run), SpringBone;
// finish: joint matrices (when neither ran), morphs and expressions.
void RunStateStage(EvaluationWorkItem& Item);
void RunPoseStage(EvaluationWorkItem& Item);
void RunAdjustStage(EvaluationWorkItem& Item);
void RunSpringBoneStage(EvaluationWorkItem& Item);
void RunFinishStage(EvaluationWorkItem& Item);

// An AnimationGraph animator whose profile is not in the animation graph plays the default profile instead, or holds
// the bind pose when no graph is loaded. Reported once per profile name, so a misspelled name does not go unnoticed.
void ReportMissingGraphProfile(
    const AnimationGraphStore& Graphs,
    const AnimationGraphPlayerComponent* GraphPlayer,
    world::EntityId Entity,
    EntityAnimationCache& State
);

void CacheHumanoidJointIndices(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData* Avatar,
    CachedHumanoidJoints& Out
);

}  // namespace plana::anim
