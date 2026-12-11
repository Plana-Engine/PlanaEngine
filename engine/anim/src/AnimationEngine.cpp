#include "plana/anim/AnimationEngine.h"

#include <map>
#include <utility>

#include "AnimationEvaluation.h"
#include "AnimationWriteKey.h"
#include "plana/core/EnumNames.h"

namespace plana::anim {

namespace {

[[nodiscard]] constexpr u32 StageBit(AnimationStage Stage) noexcept {
    return 1u << static_cast<u32>(Stage);
}

[[nodiscard]] constexpr AnimationStage PreviousStage(AnimationStage Stage) noexcept {
    return Stage == AnimationStage::Prepare ? AnimationStage::Prepare
                                            : static_cast<AnimationStage>(static_cast<u32>(Stage) - 1u);
}

// This tick's animation requests, the last one per entity.
struct TickRequests {
    std::map<world::EntityId, AnimationExternalDriveRequest> Drives;
    std::map<world::EntityId, std::string> Actions;
    std::map<world::EntityId, AnimationUpperBodyActionRequest> UpperBodyActions;
    std::map<world::EntityId, LocomotionAnimationState> Postures;
    std::map<world::EntityId, AnimationMovementRequest> Movements;
};

TickRequests TakeTickRequests(AnimationPrepareWorld TargetWorld) {
    TickRequests Out;
    // External clock drives of this tick, the last one per entity. Every step takes them (a paused tick too, which the
    // driver also sends for), so none waits for a later step.
    for (AnimationExternalDriveRequest& Drive : TargetWorld.TakeRequests<AnimationExternalDriveRequest>()) {
        const world::EntityId Key = TargetWorld.Resolve(Drive.Target);
        Out.Drives.insert_or_assign(Key, std::move(Drive));
    }
    // One-shot actions of this tick, the last one per entity.
    for (AnimationActionRequest& Action : TargetWorld.TakeRequests<AnimationActionRequest>()) {
        Out.Actions.insert_or_assign(TargetWorld.Resolve(Action.Target), std::move(Action.StateName));
    }
    for (AnimationUpperBodyActionRequest& Action : TargetWorld.TakeRequests<AnimationUpperBodyActionRequest>()) {
        const world::EntityId Key = TargetWorld.Resolve(Action.Target);
        Out.UpperBodyActions.insert_or_assign(Key, std::move(Action));
    }
    // Physics posture and movement of this tick, the last one per entity.
    for (const AnimationPostureRequest& Posture : TargetWorld.TakeRequests<AnimationPostureRequest>()) {
        Out.Postures.insert_or_assign(TargetWorld.Resolve(Posture.Target), Posture.Posture);
    }
    for (const AnimationMovementRequest& Movement : TargetWorld.TakeRequests<AnimationMovementRequest>()) {
        const world::EntityId Key = TargetWorld.Resolve(Movement.Target);
        Out.Movements.insert_or_assign(Key, Movement);
    }
    return Out;
}

// Applies the entity's requests of this tick to its carried state; returns whether an external clock drives it.
bool ApplyTickRequests(
    TickRequests& Requests,
    world::EntityId Entity,
    const AnimatorComponent* Animator,
    const AnimationGraphPlayerComponent* GraphPlayer,
    bool Advancing,
    AnimatorRuntimeComponent& Run,
    SpringBoneRuntimeComponent* SpringRun
) {
    if (const auto Posture = Requests.Postures.find(Entity); Posture != Requests.Postures.end()) {
        Run.LocomotionState = Posture->second;
    }
    if (const auto Movement = Requests.Movements.find(Entity); Movement != Requests.Movements.end()) {
        Run.LocalMoveVelocityMps = Movement->second.LocalMoveVelocityMps;
        Run.LocomotionSpeedMps = Movement->second.LocomotionSpeedMps;
        Run.LocalMoveInput = Movement->second.LocalMoveInput;
        Run.LocalMoveLimits = Movement->second.LocalMoveLimits;
        Run.Crouching = Movement->second.Crouching;
    }
    // External clock drive: an advancing step plays it only when one was sent this tick, so a removed driver
    // releases the Animator on the next tick. Zero-dt refreshes keep the last tick's drive instead of falling back
    // to the Animator's clip for one frame.
    bool ExternalDrive = false;
    if (Animator != nullptr) {
        const auto Sent = Requests.Drives.find(Entity);
        if (Sent != Requests.Drives.end()) {
            Run.ExternalClipPath = std::move(Sent->second.ClipPath);
            Run.ExternalTimeSec = Sent->second.TimeSec;
            if (Sent->second.Cut && SpringRun != nullptr) {
                ResetSpringBoneSimulation(SpringRun->Simulation);
            }
        }
        const bool DriveSent = Sent != Requests.Drives.end();
        if (Advancing) {
            Run.ExternalDriveApplied = DriveSent;
        }
        ExternalDrive = DriveSent || Run.ExternalDriveApplied;

        if (const auto Action = Requests.Actions.find(Entity); Action != Requests.Actions.end()) {
            Run.ActionRestart = Action->second == Run.ActionStateName;
            Run.ActionStateName = std::move(Action->second);
        }
        if (const auto Upper = Requests.UpperBodyActions.find(Entity); Upper != Requests.UpperBodyActions.end()) {
            Run.UpperBodyActionName = std::move(Upper->second.ActionName);
            Run.UpperBodyActionWeight = Upper->second.Weight;
            Run.UpperBodyTimeSec = 0.0f;
            Run.ActiveUpperBodyAction.clear();
        }
        ResolveTargetState(*Animator, GraphPlayer, Run);
    }
    return ExternalDrive;
}

}  // namespace

struct AnimationEngine::ImplState {
    // Rebuildable per-entity caches (asset leases, joint indices, rigs, scratch), keyed by the SkinnedMesh entity they
    // were made for. The prepare stage drops the entries whose entity or SkinnedMesh is gone (no despawn hook), and
    // dropping them all never changes the result: what the next tick reads back is in AnimatorRuntimeComponent, what
    // other modules read is in SkinnedMeshRuntimeComponent.
    std::map<world::EntityId, EntityAnimationCache> CachesByEntity;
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
    std::vector<world::EntityId> RequiredPoseEntities;

    core::WorldPosition64 ViewerWorldPosition{0.0, 0.0, 0.0};
    AnimationLodThrottleConfig ThrottleConfig{};

    // Stages run since the last prepare stage (bit per AnimationStage) and the delta that stage was given.
    u32 StagesRun = 0;
    f32 StepDeltaSec = 0.0f;
    // Counted by the prepare stage, published by the finish stage.
    u32 ThrottledEntities = 0;
    u32 SpringEntities = 0;
    u32 SpringJoints = 0;
    u32 SpringJointsOverBudget = 0;
    f64 StepDurationMs = 0.0;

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
        const asset::HumanoidAvatarPtr& TargetAvatar,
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
            Slot.Lease = WaitIfLoading ? Assets.LoadAnimationSync(LogicalPath) : Assets.LoadAnimationAsync(LogicalPath);
            Slot.CachedSourceAvatarPath.clear();
            Slot.CachedSourceAvatar.reset();
            Slot.CachedRigPair.reset();
        } else if (WaitIfLoading && Assets.GetAnimationState(Slot.Lease) == asset::AssetLoadState::Loading) {
            Assets.WaitAllPending();
        }

        if (!Slot.Lease.IsValid()) {
            return Out;
        }
        Out.Clip = Assets.GetAnimationEngine(Slot.Lease);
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
            Slot.SourceSkeletonLease = WaitIfLoading ? Assets.LoadSkeletonSync(SourceAvatar->SkeletonLogicalPath)
                                                     : Assets.LoadSkeletonAsync(SourceAvatar->SkeletonLogicalPath);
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
            Slot.CachedTargetSkeletonHash == TargetSkeleton.ContentHash && Slot.CachedTargetAvatar == TargetAvatar) {
            Out.RigPair = Slot.CachedRigPair;
            return Out;
        }

        const RetargetPairKey PairKey{
            .SourceSkeletonHash = Out.SourceSkeleton->ContentHash,
            .TargetSkeletonHash = TargetSkeleton.ContentHash,
            .SourceAvatar = Slot.CachedSourceAvatar,
            .TargetAvatar = TargetAvatar,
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
        Slot.CachedTargetAvatar = TargetAvatar;
        Slot.CachedRigPair = Out.RigPair;
        return Out;
    }

    void ResolveTurnAround(
        asset::AssetManager& Assets,
        EntityAnimationCache& State,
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
                    ResolveClipWithRetarget(Assets, Slot, ClipPath, Skeleton, State.Avatar, WaitIfLoading)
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
        EntityAnimationCache& State,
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
                ResolveClipWithRetarget(Assets, Slot, ClipPath, Skeleton, State.Avatar, WaitIfLoading)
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
            Animation,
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

    // Entities whose pose another entity reads this tick (a LeaderPose follower, a bone socket): evaluated even when
    // hidden. Sorted.
    void CollectRequiredPoseEntities(AnimationPrepareWorld TargetWorld) {
        RequiredPoseEntities.clear();
        TargetWorld.Each<LeaderPoseComponent>([&](world::EntityId Entity, const LeaderPoseComponent& Follower) {
            if (!world::IsShown(TargetWorld, Entity) || !Follower.Leader.IsSet()) {
                return;
            }
            const world::EntityId LeaderEntity = TargetWorld.Resolve(Follower.Leader);
            if (LeaderEntity.IsValid() && LeaderEntity != Entity) {
                RequiredPoseEntities.push_back(LeaderEntity);
            }
        });
        TargetWorld.Each<world::BoneSocketComponent, world::ChildOfComponent>(
            [&](world::EntityId AttachEntity,
                const world::BoneSocketComponent& Socket,
                const world::ChildOfComponent& ChildOf) {
                if (Socket.SocketName.empty()) {
                    return;
                }
                const world::EntityId HostEntity = TargetWorld.Resolve(ChildOf.Parent);
                if (HostEntity.IsValid() && HostEntity != AttachEntity) {
                    RequiredPoseEntities.push_back(HostEntity);
                }
            }
        );
        std::ranges::sort(RequiredPoseEntities);
    }

    // SpringBone secondary physics is opt-in per entity (SpringBoneComponent) and needs cooked avatar spring data. Rig
    // (re)builds allocate here on the main thread, never inside the jobs. Returns whether the entity simulates it.
    bool PrepareSpringRig(
        const SpringBoneComponent* SpringComponent,
        const asset::SkeletonAssetPtr& SkeletonPtr,
        EntityAnimationCache& State,
        SpringBoneRuntimeComponent* SpringRun
    ) {
        const bool SpringActive = SpringComponent != nullptr && SpringRun != nullptr && SpringComponent->Enabled &&
            SpringTuningSnapshot.Enabled && State.Avatar != nullptr && !State.Avatar->SpringBones.IsEmpty();
        if (SpringActive) {
            if (!State.SpringRig.RigBuilt || State.SpringRigAvatar != State.Avatar ||
                State.SpringRigSkeleton != SkeletonPtr ||
                State.SpringRigMaxJoints != SpringTuningSnapshot.MaxJointsPerEntity) {
                BuildSpringBoneRig(
                    *SkeletonPtr,
                    State.Avatar->SpringBones,
                    SpringTuningSnapshot.MaxJointsPerEntity,
                    State.SpringRig
                );
                State.SpringRigAvatar = State.Avatar;
                State.SpringRigSkeleton = SkeletonPtr;
                State.SpringRigMaxJoints = SpringTuningSnapshot.MaxJointsPerEntity;
                if (State.SpringRig.JointsOverBudget > 0u) {
                    PLANA_LOG_WARN(
                        Animation,
                        "SpringBone budget of {} joints per entity leaves {} swinging joints unsimulated; raise "
                        "solver.max_joints_per_entity",
                        SpringTuningSnapshot.MaxJointsPerEntity,
                        State.SpringRig.JointsOverBudget
                    );
                }
            }
            ++SpringEntities;
            // Sized on the main thread; a rebuilt rig with the same layout keeps the carried swing.
            PrepareSpringBoneSimulation(State.SpringRig, SpringRun->Simulation);
            SpringJoints += static_cast<u32>(State.SpringRig.SimJoints.size());
            SpringJointsOverBudget += State.SpringRig.JointsOverBudget;
        } else if (SpringRun != nullptr && SpringRun->Simulation.SimInitialized) {
            // Disabled at runtime: forget the swing so re-enabling restarts from the animated pose.
            ResetSpringBoneSimulation(SpringRun->Simulation);
        }
        return SpringActive;
    }

    // Distant crowd animation update throttling (never throttles RootMotion or Ragdoll): true when the entity skips
    // this tick (its time adds up for the tick it runs); OutEffectiveDeltaSec is the time it advances by when it runs.
    bool SkipThrottled(
        world::EntityId Entity,
        AnimatorRuntimeComponent& Run,
        const SkinnedMeshRuntimeComponent& MeshRun,
        const AnimatorComponent* Animator,
        const AnimationGraphPlayerComponent* GraphPlayer,
        const world::TransformComponent* TransformComponent,
        f32 DeltaSec,
        f32& OutEffectiveDeltaSec
    ) {
        bool GraphExtractsRootMotion = false;
        if (GraphPlayer != nullptr && Run.TargetState != LocomotionAnimationState::Grounded) {
            if (const AnimationGraphProfile* Profile = Graphs.FindProfile(GraphPlayer->Profile)) {
                const char* StateKey =
                    (Run.TargetState == LocomotionAnimationState::CustomState && !Run.TargetCustomStateName.empty())
                    ? Run.TargetCustomStateName.c_str()
                    : core::EnumName(Run.TargetState).data();
                if (const auto StIt = Profile->StateClips.find(StateKey); StIt != Profile->StateClips.end()) {
                    GraphExtractsRootMotion = StIt->second.ExtractRootMotion;
                }
            }
        }
        const bool CanThrottle = ThrottleConfig.Enabled && TransformComponent != nullptr &&
            !MeshRun.ModelSpaceMatrices.empty() && !Run.RagdollDriven &&
            (Animator == nullptr ||
             (!Animator->EnableRootMotion && !GraphExtractsRootMotion &&
              Run.TargetState != LocomotionAnimationState::CustomState &&
              Run.TargetState != LocomotionAnimationState::Ragdoll));
        if (CanThrottle && DeltaSec > 0.0f) {
            const core::DVec3 ViewDelta = TransformComponent->Position.OffsetFrom(ViewerWorldPosition);
            const f64 DistanceM = std::sqrt(glm::dot(ViewDelta, ViewDelta));
            u32 Stride = 1u;
            if (DistanceM >= static_cast<f64>(ThrottleConfig.QuarterRateDistanceM)) {
                Stride = 4u;
            } else if (DistanceM >= static_cast<f64>(ThrottleConfig.HalfRateDistanceM)) {
                Stride = 2u;
            }
            Run.AccumulatedThrottleSec += DeltaSec;
            if (Stride > 1u && ((static_cast<u64>(Entity.Index) + StepsExecuted) % Stride) != 0ULL) {
                return true;
            }
            OutEffectiveDeltaSec = Run.AccumulatedThrottleSec;
            Run.AccumulatedThrottleSec = 0.0f;
        } else {
            Run.AccumulatedThrottleSec = 0.0f;
        }
        return false;
    }

    // The clips the Animator plays this tick: its single clip, or the graph profile's blend space, motion matching,
    // turn-around and state clips, and the upper-body layer.
    void ResolveAnimatorClips(
        asset::AssetManager& Assets,
        EntityAnimationCache& State,
        EvaluationWorkItem& Item,
        const asset::SkeletonAssetPtr& SkeletonPtr,
        const AnimatorRuntimeComponent& Run,
        bool WaitForAssets
    ) {
        Item.GraphProfile = Item.GraphPlayer != nullptr ? Graphs.FindProfile(Item.GraphPlayer->Profile) : nullptr;

        if (Item.ClipPlayer != nullptr) {
            Item.PlayerClip = ResolveClipWithRetarget(
                Assets,
                State.PlayerClipLease,
                Item.ClipPlayer->ClipAssetPath,
                *SkeletonPtr,
                State.Avatar,
                WaitForAssets
            );
        } else if (Item.GraphProfile != nullptr) {
            Item.GraphSamples2D.reserve(Item.GraphProfile->LocomotionSamples2D.size());
            for (const BlendSpaceSample2D& Sample : Item.GraphProfile->LocomotionSamples2D) {
                ClipLeaseSlot& Slot = State.GraphClipLeases[Sample.ClipPath];
                Item.GraphSamples2D.push_back(
                    EvaluateSampleInput{
                        .Ref = ResolveClipWithRetarget(
                            Assets,
                            Slot,
                            Sample.ClipPath,
                            *SkeletonPtr,
                            State.Avatar,
                            WaitForAssets
                        ),
                        .VelocityLocal = Sample.VelocityLocal,
                        .PlaybackScale = Sample.PlaybackScale,
                    }
                );
            }
            ResolveMotionMatching(Assets, State, Item, *SkeletonPtr, WaitForAssets);
            ResolveTurnAround(Assets, State, Item, *SkeletonPtr, WaitForAssets);
            if (const auto JumpIt =
                    Item.GraphProfile->StateClips.find(std::string(core::EnumName(LocomotionAnimationState::Jumping)));
                JumpIt != Item.GraphProfile->StateClips.end() && !JumpIt->second.LandClipPath.empty()) {
                const auto Resolve = [&](const std::string& ClipPath) {
                    return ResolveClipWithRetarget(
                        Assets,
                        State.GraphClipLeases[ClipPath],
                        ClipPath,
                        *SkeletonPtr,
                        State.Avatar,
                        WaitForAssets
                    );
                };
                Item.LandClip = Resolve(JumpIt->second.LandClipPath);
                for (const std::string& ClipPath : JumpIt->second.MovingLandClips) {
                    Item.MovingLandClips.push_back(Resolve(ClipPath));
                }
                Item.LandContactSec = JumpIt->second.LandContactSec;
                Item.LandBlendOutSec = JumpIt->second.LandBlendOutSec;
            }
            if (Run.TargetState != LocomotionAnimationState::Grounded) {
                const char* StateKey =
                    (Run.TargetState == LocomotionAnimationState::CustomState && !Run.TargetCustomStateName.empty())
                    ? Run.TargetCustomStateName.c_str()
                    : core::EnumName(Run.TargetState).data();
                if (const auto StIt = Item.GraphProfile->StateClips.find(StateKey);
                    StIt != Item.GraphProfile->StateClips.end()) {
                    ClipLeaseSlot& Slot = State.GraphClipLeases[StIt->second.ClipPath];
                    Item.ActiveStateClip = ResolveClipWithRetarget(
                        Assets,
                        Slot,
                        StIt->second.ClipPath,
                        *SkeletonPtr,
                        State.Avatar,
                        WaitForAssets
                    );
                    Item.ActiveStateLooping = StIt->second.Looping;
                    Item.ActiveStateExtractsRootMotion = StIt->second.ExtractRootMotion;
                    Item.ActiveStateOnFinish = StIt->second.OnFinishState;
                    Item.MovingStateSpeedMps = StIt->second.MovingSpeedMps;
                    Item.FallStartSec = StIt->second.FallStartSec;
                    Item.AirStartSec = StIt->second.AirStartSec;
                    Item.AirBlendSec = StIt->second.AirBlendSec;
                    Item.AirRiseSpeedMps = StIt->second.AirRiseSpeedMps;
                    Item.AirFallSpeedMps = StIt->second.AirFallSpeedMps;
                    if (!StIt->second.AirClipPath.empty()) {
                        Item.AirStateClip = ResolveClipWithRetarget(
                            Assets,
                            State.GraphClipLeases[StIt->second.AirClipPath],
                            StIt->second.AirClipPath,
                            *SkeletonPtr,
                            State.Avatar,
                            WaitForAssets
                        );
                    }
                    for (const std::string& ClipPath : StIt->second.MovingAirClips) {
                        Item.MovingAirClips.push_back(ResolveClipWithRetarget(
                            Assets,
                            State.GraphClipLeases[ClipPath],
                            ClipPath,
                            *SkeletonPtr,
                            State.Avatar,
                            WaitForAssets
                        ));
                    }
                    for (const std::string& ClipPath : StIt->second.MovingClips) {
                        Item.MovingStateClips.push_back(ResolveClipWithRetarget(
                            Assets,
                            State.GraphClipLeases[ClipPath],
                            ClipPath,
                            *SkeletonPtr,
                            State.Avatar,
                            WaitForAssets
                        ));
                    }
                } else if (
                    Run.TargetState == LocomotionAnimationState::CustomState &&
                    !Item.GraphPlayer->OverrideClipPath.empty()
                ) {
                    Item.ActiveStateClip = ResolveClipWithRetarget(
                        Assets,
                        State.OverrideClipLease,
                        Item.GraphPlayer->OverrideClipPath,
                        *SkeletonPtr,
                        State.Avatar,
                        WaitForAssets
                    );
                    Item.ActiveStateLooping = true;
                    Item.ActiveStateExtractsRootMotion = false;
                }
            }
        }
        ReportMissingGraphProfile(Graphs, Item.GraphPlayer, Item.Entity, State);

        // Resolve optional Upper-Body layer clip (from GraphProfile or direct clip path).
        if (!Run.TargetUpperBodyAction.empty() && Run.TargetUpperBodyWeight > 1e-3f) {
            std::string LayerClipPath;
            if (Item.GraphProfile != nullptr) {
                if (const auto LayerIt = Item.GraphProfile->UpperBodyLayers.find(Run.TargetUpperBodyAction);
                    LayerIt != Item.GraphProfile->UpperBodyLayers.end()) {
                    LayerClipPath = LayerIt->second.ClipPath;
                    Item.UpperLayerAdditive = LayerIt->second.Additive;
                    Item.UpperLayerLooping = LayerIt->second.Looping;
                    Item.UpperSpineFeather = LayerIt->second.SpineFeatherWeight;
                    Item.UpperChestFeather = LayerIt->second.ChestFeatherWeight;
                }
            }
            if (LayerClipPath.empty() && Run.TargetUpperBodyAction.find('/') != std::string::npos) {
                LayerClipPath = Run.TargetUpperBodyAction;
            }
            if (!LayerClipPath.empty()) {
                ClipLeaseSlot& Slot = State.GraphClipLeases[LayerClipPath];
                Item.UpperLayerClip =
                    ResolveClipWithRetarget(Assets, Slot, LayerClipPath, *SkeletonPtr, State.Avatar, WaitForAssets);
            }
        }
    }

    // Adds the runtime components anim owns where their game components are and removes them where those are gone;
    // drops the caches of entities without a SkinnedMesh.
    void MatchRuntimeComponents(AnimationPrepareWorld TargetWorld) {
        // Every SkinnedMesh entity carries its animation state in an AnimatorRuntimeComponent, which starts from its
        // Animator. Add the missing ones before any pointer into that pool is taken (the work items below hold them
        // while the jobs run).
        std::vector<world::EntityId> MissingCarried;
        TargetWorld.Each<SkinnedMeshComponent>([&](world::EntityId Entity, const SkinnedMeshComponent&) {
            if (TargetWorld.TryGet<AnimatorRuntimeComponent>(Entity) == nullptr) {
                MissingCarried.push_back(Entity);
            }
        });
        TargetWorld.MatchRuntimeComponents<AnimatorRuntimeComponent>();
        for (const world::EntityId Entity : MissingCarried) {
            if (auto* Carried = TargetWorld.RuntimeOf<AnimatorRuntimeComponent>(Entity)) {
                *Carried = MakeAnimatorRuntime(TargetWorld.TryGet<AnimatorComponent>(Entity));
            }
        }
        TargetWorld.MatchRuntimeComponents<SkinnedMeshRuntimeComponent>();
        TargetWorld.MatchRuntimeComponents<SpringBoneRuntimeComponent>();
        TargetWorld.MatchRuntimeComponents<world::BoneSocketRuntimeComponent>();
        // Caches of entities that are gone or lost their SkinnedMesh.
        std::erase_if(CachesByEntity, [&](const auto& Entry) {
            return !TargetWorld.Has<SkinnedMeshComponent>(Entry.first);
        });
    }

    // Points the work item at its entity's components again (a system between two stages may have added or removed
    // components, moving them); marks it Gone when the entity or its animation components are no longer there.
    void BindWorkItem(AnimationStageWorld TargetWorld, EvaluationWorkItem& Item) {
        if (Item.Gone) {
            return;
        }
        const world::EntityId Entity = Item.Entity;
        const auto StateIt = CachesByEntity.find(Entity);
        auto* const Mesh = TargetWorld.IsAlive(Entity) ? TargetWorld.TryGet<SkinnedMeshComponent>(Entity) : nullptr;
        auto* const Carried = Mesh != nullptr ? TargetWorld.TryGet<AnimatorRuntimeComponent>(Entity) : nullptr;
        auto* const MeshRun = Mesh != nullptr ? TargetWorld.TryGet<SkinnedMeshRuntimeComponent>(Entity) : nullptr;
        const AnimatorComponent* Animator = nullptr;
        const AnimationClipPlayerComponent* ClipPlayer = nullptr;
        const AnimationGraphPlayerComponent* GraphPlayer = nullptr;
        if (Carried != nullptr && StateIt != CachesByEntity.end() && Item.Animator != nullptr) {
            if (Item.ExternalDrive) {
                Animator = &StateIt->second.DrivenAnimator;
                ClipPlayer = &StateIt->second.DrivenClipPlayer;
            } else {
                Animator = TargetWorld.TryGet<AnimatorComponent>(Entity);
                ClipPlayer = TargetWorld.TryGet<AnimationClipPlayerComponent>(Entity);
                GraphPlayer = TargetWorld.TryGet<AnimationGraphPlayerComponent>(Entity);
            }
        }
        // A player taken off between two stages: the clips this tick resolved for it are no longer what it plays.
        const bool PlayerGone = (Item.ClipPlayer != nullptr && ClipPlayer == nullptr) ||
            (Item.GraphPlayer != nullptr && GraphPlayer == nullptr);
        if (Carried == nullptr || MeshRun == nullptr || StateIt == CachesByEntity.end() ||
            (Item.Animator != nullptr && Animator == nullptr) || PlayerGone) {
            Item.Gone = true;
            Item.State = nullptr;
            Item.Carried = nullptr;
            Item.MeshRun = nullptr;
            return;
        }
        Item.State = &StateIt->second;
        Item.Carried = Carried;
        Item.MeshRun = MeshRun;
        Item.SkeletonMesh = Mesh;
        Item.Animator = Animator;
        Item.ClipPlayer = ClipPlayer;
        Item.GraphPlayer = GraphPlayer;
        Item.FootComponent = TargetWorld.TryGet<FootPlacementComponent>(Entity);
        Item.FootRun = TargetWorld.TryGet<FootPlacementRuntimeComponent>(Entity);
        Item.FootLock = TargetWorld.TryGet<FootLockComponent>(Entity);
        Item.Lean = TargetWorld.TryGet<LocomotionLeanComponent>(Entity);
        Item.StrideWarping = TargetWorld.TryGet<StrideWarpingComponent>(Entity);
        Item.Landing = TargetWorld.TryGet<LandingAbsorptionComponent>(Entity);
        Item.Crouch = TargetWorld.TryGet<CrouchPoseComponent>(Entity);
        Item.LookAtComponent = TargetWorld.TryGet<LookAtIkComponent>(Entity);
        Item.HandComponent = TargetWorld.TryGet<HandIkComponent>(Entity);
        Item.Expression = TargetWorld.TryGet<ExpressionComponent>(Entity);
        if (Item.SpringComponent != nullptr) {
            Item.SpringComponent = TargetWorld.TryGet<SpringBoneComponent>(Entity);
            Item.SpringRun = TargetWorld.TryGet<SpringBoneRuntimeComponent>(Entity);
            if (Item.SpringRun == nullptr) {
                Item.SpringComponent = nullptr;
            }
        }
    }

    [[nodiscard]] const EntityAnimationCache* FindResolvedState(world::EntityId Entity) const noexcept {
        if (!Entity.IsValid()) {
            return nullptr;
        }
        const auto Found = CachesByEntity.find(Entity);
        if (Found == CachesByEntity.end()) {
            return nullptr;
        }
        if (Found->second.LeaderEntity.IsValid() && Found->second.LeaderEntity != Entity) {
            const auto LeaderIt = CachesByEntity.find(Found->second.LeaderEntity);
            if (LeaderIt != CachesByEntity.end()) {
                return &LeaderIt->second;
            }
        }
        return &Found->second;
    }
};

AnimationEngine::AnimationEngine()
    : Impl(std::make_unique<ImplState>()) {}

AnimationEngine::~AnimationEngine() {
    if (Impl) {
        Impl->CachesByEntity.clear();
    }
}

namespace {

// Whether any entity hangs on a bone socket, whose world pose then changes with the pose just evaluated.
bool HasBoneSockets(const world::World& TargetWorld) {
    bool Found = false;
    TargetWorld.Each<world::BoneSocketComponent>([&](world::EntityId /*Entity*/, const world::BoneSocketComponent&) {
        Found = true;
    });
    return Found;
}

// Where the socket (or joint) named SocketName sits in the host's model space this tick; Found false while the host has
// no pose or no such socket or joint. An avatar socket adds its own offset, rotation and scale to its joint.
[[nodiscard]] world::BoneSocketRuntimeComponent PlaceBoneSocket(
    const EntityAnimationCache* HostState,
    std::span<const core::Mat4> HostModelMatrices,
    asset::AssetManager& Assets,
    const std::string& SocketName
) {
    if (HostState == nullptr || HostModelMatrices.empty() || SocketName.empty()) {
        return {};
    }
    i32 JointIndex = -1;
    core::Mat4 SocketFromJoint{1.0f};
    core::Vec3 SocketScale{1.0f, 1.0f, 1.0f};
    if (HostState->Avatar != nullptr) {
        if (const asset::BoneSocketDescription* Description = HostState->Avatar->FindSocket(SocketName);
            Description != nullptr && Description->JointIndex >= 0) {
            JointIndex = Description->JointIndex;
            SocketFromJoint =
                glm::translate(core::Mat4{1.0f}, Description->LocalOffset) * glm::mat4_cast(Description->LocalRotation);
            SocketScale = Description->LocalScale;
        }
    }
    if (JointIndex < 0 && HostState->SkeletonLease.IsValid()) {
        if (const asset::SkeletonAssetPtr HostSkeleton = Assets.GetSkeleton(HostState->SkeletonLease)) {
            JointIndex = HostSkeleton->FindJointIndexByName(SocketName);
        }
    }
    if (JointIndex < 0 || std::cmp_greater_equal(JointIndex, HostModelMatrices.size())) {
        return {};
    }
    const core::Mat4 SocketModel = HostModelMatrices[static_cast<usize>(JointIndex)] * SocketFromJoint;
    return world::BoneSocketRuntimeComponent{
        .Found = true,
        .OffsetM = core::Vec3{SocketModel[3]},
        .Rotation = glm::normalize(core::ExtractRotation(SocketModel)),
        .Scale = SocketScale,
    };
}

}  // namespace

void AnimationEngine::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<SkinnedMeshComponent>();
    TargetWorld.RegisterComponent<AnimatorComponent>();
    TargetWorld.RegisterComponent<AnimationClipPlayerComponent>();
    TargetWorld.RegisterComponent<AnimationGraphPlayerComponent>();
    TargetWorld.RegisterComponent<FootPlacementComponent>();
    TargetWorld.RegisterComponent<FootPlacementRuntimeComponent>();
    TargetWorld.RegisterComponent<FootLockComponent>();
    TargetWorld.RegisterComponent<LocomotionLeanComponent>();
    TargetWorld.RegisterComponent<StrideWarpingComponent>();
    TargetWorld.RegisterComponent<LandingAbsorptionComponent>();
    TargetWorld.RegisterComponent<CrouchPoseComponent>();
    TargetWorld.RegisterComponent<LookAtIkComponent>();
    TargetWorld.RegisterComponent<HandIkComponent>();
    TargetWorld.RegisterComponent<ExpressionComponent>();
    TargetWorld.RegisterComponent<SpringBoneComponent>();
    TargetWorld.RegisterComponent<AnimatorRuntimeComponent>();
    TargetWorld.RegisterComponent<SkinnedMeshRuntimeComponent>();
    TargetWorld.RegisterComponent<SpringBoneRuntimeComponent>();
    TargetWorld.RegisterRequest<AnimationActionRequest>();
    TargetWorld.RegisterRequest<AnimationUpperBodyActionRequest>();
    TargetWorld.RegisterRequest<AnimationExternalDriveRequest>();
    TargetWorld.RegisterRequest<AnimationPostureRequest>();
    TargetWorld.RegisterRequest<AnimationMovementRequest>();
    TargetWorld.RegisterRequest<AnimationRagdollPoseRequest>();
    TargetWorld.RegisterMessage<AnimationNotifyMessage>();
}

void AnimationEngine::ResetCaches() {
    if (Impl) {
        Impl->CachesByEntity.clear();
        Impl->RigPairs.clear();
        Impl->MotionDatabases.clear();
        Impl->WorkItems.clear();
        Impl->RequiredPoseEntities.clear();
        Impl->LastEvaluatedEntities = 0;
        Impl->LastThrottledEntities = 0;
        Impl->LastEvaluatedJoints = 0;
        Impl->LastSpringEntities = 0;
        Impl->LastSpringJoints = 0;
        Impl->LastSpringJointsOverBudget = 0;
    }
}

void AnimationEngine::ResetState() {
    ResetCaches();
    if (Impl) {
        Impl->SpringSimTimeSec = 0.0;
    }
}

AnimationGraphStore& AnimationEngine::GetAnimationGraphStore() noexcept {
    return Impl->Graphs;
}

const AnimationGraphStore& AnimationEngine::GetAnimationGraphStore() const noexcept {
    return Impl->Graphs;
}

SpringBoneTuningStore& AnimationEngine::GetSpringBoneTuning() noexcept {
    return Impl->SpringTuning;
}

const SpringBoneTuningStore& AnimationEngine::GetSpringBoneTuning() const noexcept {
    return Impl->SpringTuning;
}

void AnimationEngine::SetViewerWorldPosition(const core::WorldPosition64& ViewerPosition) noexcept {
    if (Impl) {
        Impl->ViewerWorldPosition = ViewerPosition;
    }
}

void AnimationEngine::SetLodThrottleConfig(const AnimationLodThrottleConfig& Config) noexcept {
    if (Impl) {
        Impl->ThrottleConfig = Config;
    }
}

void AnimationEngine::Step(
    world::World& TargetWorld,
    asset::AssetManager& Assets,
    core::JobSystem& Jobs,
    f32 DeltaSec,
    bool WaitForAssets
) {
    Prepare(AnimationPrepareWorld(TargetWorld, AnimationWrite), Assets, DeltaSec, WaitForAssets);
    for (const AnimationStageSystem& Stage : AnimationStageOrder) {
        if (Stage.Stage != AnimationStage::Prepare && Stage.Stage != AnimationStage::Finish) {
            RunStage(Stage.Stage, AnimationStageWorld(TargetWorld, AnimationWrite), Jobs);
        }
    }
    Finish(AnimationFinishWorld(TargetWorld, AnimationWrite), Assets, Jobs);
    // world.sync_animated_transforms: bone socket children follow the bones just placed.
    if (HasBoneSockets(std::as_const(TargetWorld))) {
        TargetWorld.SyncTransforms();
    }
}

void AnimationEngine::RunStage(AnimationStage Stage, AnimationStageWorld TargetWorld, core::JobSystem& Jobs) {
    PLANA_ASSERT(
        Stage != AnimationStage::Prepare && Stage != AnimationStage::Finish,
        "anim.prepare and anim.finish run through AnimationEngine::Prepare and Finish"
    );
    core::Timer StageTimer;
    (void)RunItems(Stage, TargetWorld, Jobs);
    Impl->StepDurationMs += StageTimer.ElapsedMs();
}

bool AnimationEngine::RunItems(AnimationStage Stage, AnimationStageWorld TargetWorld, core::JobSystem& Jobs) {
    // Each stage continues the work of the one before it this tick; a disabled stage stops the ones after it, except
    // the adjust and spring_bone stages: without them the pose is shown as sampled (the stages after them still build
    // its matrices).
    const bool AfterPose = Stage == AnimationStage::SpringBone || Stage == AnimationStage::Finish;
    const AnimationStage Needed = AfterPose ? AnimationStage::Pose : PreviousStage(Stage);
    if ((Impl->StagesRun & StageBit(Needed)) == 0u) {
        return false;
    }
    PLANA_PROFILE_SCOPE("AnimationEngine::RunStage");
    for (EvaluationWorkItem& Item : Impl->WorkItems) {
        Impl->BindWorkItem(TargetWorld, Item);
    }
    void (*PerItem)(EvaluationWorkItem&) = nullptr;
    switch (Stage) {
        case AnimationStage::Prepare:
            return false;
        case AnimationStage::State:
            PerItem = &RunStateStage;
            break;
        case AnimationStage::Trajectory:
            PerItem = &PredictLocomotionTrajectory;
            break;
        case AnimationStage::MotionMatching:
            PerItem = &SearchMotionMatching;
            break;
        case AnimationStage::Pose:
            PerItem = &RunPoseStage;
            break;
        case AnimationStage::Adjust:
            PerItem = &RunAdjustStage;
            break;
        case AnimationStage::SpringBone:
            PerItem = &RunSpringBoneStage;
            break;
        case AnimationStage::Finish:
            PerItem = &RunFinishStage;
            break;
    }
    const auto RunRange = [&](u32 Begin, u32 End) {
        for (u32 Index = Begin; Index < End; ++Index) {
            if (!Impl->WorkItems[Index].Gone) {
                PerItem(Impl->WorkItems[Index]);
            }
        }
    };
    if (Impl->WorkItems.size() >= 2u && Jobs.IsInitialized()) {
        Jobs.Wait(Jobs.ParallelFor(static_cast<u32>(Impl->WorkItems.size()), 1u, RunRange));
    } else {
        RunRange(0u, static_cast<u32>(Impl->WorkItems.size()));
    }
    Impl->StagesRun |= StageBit(Stage);
    return true;
}

void AnimationEngine::Prepare(
    AnimationPrepareWorld TargetWorld,
    asset::AssetManager& Assets,
    f32 DeltaSec,
    bool WaitForAssets
) {
    PLANA_PROFILE_SCOPE("AnimationEngine::Prepare");
    core::Timer StepTimer;
    Impl->StepDeltaSec = DeltaSec;

    Impl->WorkItems.clear();
    Impl->CollectRequiredPoseEntities(TargetWorld);
    u32 ThrottledCount = 0;

    Impl->MatchRuntimeComponents(TargetWorld);

    // SpringBone wind is a pure function of accumulated simulation time (no wall clock / RNG).
    if (std::isfinite(DeltaSec) && DeltaSec > 0.0f) {
        Impl->SpringSimTimeSec += static_cast<f64>(DeltaSec);
    }
    Impl->SpringTuningSnapshot = Impl->SpringTuning.GetParams();
    Impl->SpringEntities = 0;
    Impl->SpringJoints = 0;
    Impl->SpringJointsOverBudget = 0;
    const bool Advancing = std::isfinite(DeltaSec) && DeltaSec > 0.0f;

    TickRequests Requests = TakeTickRequests(TargetWorld);

    TargetWorld.Each<SkinnedMeshComponent>([&](world::EntityId Entity, const SkinnedMeshComponent& SkeletonMesh) {
        EntityAnimationCache& State = Impl->CachesByEntity[Entity];
        const AnimatorComponent* Animator = TargetWorld.TryGet<AnimatorComponent>(Entity);
        const AnimationClipPlayerComponent* ClipPlayer =
            Animator != nullptr ? TargetWorld.TryGet<AnimationClipPlayerComponent>(Entity) : nullptr;
        const AnimationGraphPlayerComponent* GraphPlayer =
            Animator != nullptr ? TargetWorld.TryGet<AnimationGraphPlayerComponent>(Entity) : nullptr;
        auto* const CarriedPtr = TargetWorld.TryGet<AnimatorRuntimeComponent>(Entity);
        if (CarriedPtr == nullptr) {
            return;
        }
        AnimatorRuntimeComponent& Run = *CarriedPtr;
        auto* const SpringRun = TargetWorld.TryGet<SpringBoneRuntimeComponent>(Entity);
        const bool ExternalDrive =
            ApplyTickRequests(Requests, Entity, Animator, GraphPlayer, Advancing, Run, SpringRun);
        SkinnedMeshRuntimeComponent& MeshRun = *TargetWorld.TryGet<SkinnedMeshRuntimeComponent>(Entity);

        // Zero-copy LeaderPose followers reuse their leader's evaluated pose when the skeletons are content-hash
        // compatible.
        if (const auto* Follower = TargetWorld.TryGet<LeaderPoseComponent>(Entity);
            Follower != nullptr && Follower->Leader.IsSet()) {
            const world::EntityId LeaderEntity = TargetWorld.Resolve(Follower->Leader);
            if (LeaderEntity.IsValid() && LeaderEntity != Entity) {
                bool CompatibleLeader = true;
                if (!SkeletonMesh.SkeletonAssetPath.empty()) {
                    if (const auto* LeaderSkeletonMesh = TargetWorld.TryGet<SkinnedMeshComponent>(LeaderEntity);
                        LeaderSkeletonMesh != nullptr && !LeaderSkeletonMesh->SkeletonAssetPath.empty()) {
                        const std::string FollowerCooked = Assets.ResolveCookedPath(SkeletonMesh.SkeletonAssetPath);
                        const std::string LeaderCooked =
                            Assets.ResolveCookedPath(LeaderSkeletonMesh->SkeletonAssetPath);
                        if (!FollowerCooked.empty() && !LeaderCooked.empty() && FollowerCooked != LeaderCooked) {
                            CompatibleLeader = false;
                        }
                    }
                }
                if (CompatibleLeader) {
                    State.LeaderEntity = LeaderEntity;
                    MeshRun = SkinnedMeshRuntimeComponent{.ShowsLeaderPose = true};
                    return;
                }
            }
        }
        State.LeaderEntity = {};
        MeshRun.ShowsLeaderPose = false;

        const bool RequiredByFollower = std::ranges::binary_search(Impl->RequiredPoseEntities, Entity);
        if ((!world::IsShown(TargetWorld, Entity) && !RequiredByFollower) || SkeletonMesh.SkeletonAssetPath.empty()) {
            return;
        }

        if (State.CachedSkeletonPath != SkeletonMesh.SkeletonAssetPath || !State.SkeletonLease.IsValid() ||
            Assets.GetSkeletonState(State.SkeletonLease) == asset::AssetLoadState::Unloaded) {
            State.CachedSkeletonPath = SkeletonMesh.SkeletonAssetPath;
            State.SkeletonLease = WaitForAssets ? Assets.LoadSkeletonSync(SkeletonMesh.SkeletonAssetPath)
                                                : Assets.LoadSkeletonAsync(SkeletonMesh.SkeletonAssetPath);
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
        MeshRun.Avatar = State.Avatar;
        if (!State.Joints.Resolved) {
            CacheHumanoidJointIndices(*SkeletonPtr, State.Avatar.get(), State.Joints);
            // The cached clip-start yaw was measured against the previous Hips joint / T-pose.
            State.RootYawBaseValid = false;
        }

        auto* TransformComponent = TargetWorld.TryGet<world::TransformComponent>(Entity);
        // An external drive evaluates on copies played as a clip player, so the authored components stay as they are.
        if (ExternalDrive) {
            State.DrivenAnimator = *Animator;
            State.DrivenAnimator.Playing = false;
            State.DrivenClipPlayer =
                AnimationClipPlayerComponent{.ClipAssetPath = Run.ExternalClipPath, .Looping = false};
            Run.CurrentTimeSec = Run.ExternalTimeSec;
            Animator = &State.DrivenAnimator;
            ClipPlayer = &State.DrivenClipPlayer;
            GraphPlayer = nullptr;
        }

        // SpringBone secondary physics is opt-in per entity (SpringBoneComponent) and needs cooked
        // avatar spring data. Rig (re)builds allocate here on the main thread, never inside the jobs.
        const auto* SpringComponent = TargetWorld.TryGet<SpringBoneComponent>(Entity);
        const bool SpringActive = Impl->PrepareSpringRig(SpringComponent, SkeletonPtr, State, SpringRun);

        f32 EffectiveDeltaSec = DeltaSec;
        if (Impl->SkipThrottled(
                Entity,
                Run,
                MeshRun,
                Animator,
                GraphPlayer,
                TransformComponent,
                DeltaSec,
                EffectiveDeltaSec
            )) {
            ++ThrottledCount;
            return;
        }

        EvaluationWorkItem Item{};
        Item.Entity = Entity;
        Item.EffectiveDeltaSec = EffectiveDeltaSec;
        Item.SkeletonMesh = &SkeletonMesh;
        Item.Animator = Animator;
        Item.ClipPlayer = ClipPlayer;
        Item.GraphPlayer = GraphPlayer;
        Item.ExternalDrive = ExternalDrive;
        Item.FootComponent = TargetWorld.TryGet<FootPlacementComponent>(Entity);
        Item.FootRun = TargetWorld.TryGet<FootPlacementRuntimeComponent>(Entity);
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
            Item.EntityTeleportSerial = TransformComponent->TeleportSerial;
        }
        Item.State = &State;
        Item.Carried = &Run;
        Item.MeshRun = &MeshRun;
        Item.Skeleton = SkeletonPtr;
        if (SpringActive && !State.SpringRig.SimJoints.empty()) {
            Item.SpringComponent = SpringComponent;
            Item.SpringRun = SpringRun;
            Item.SpringTuning = &Impl->SpringTuningSnapshot;
            Item.TickDeltaSec = DeltaSec;
            Item.SpringSimTimeSec = Impl->SpringSimTimeSec;
        }

        if (Animator != nullptr) {
            Impl->ResolveAnimatorClips(Assets, State, Item, SkeletonPtr, Run, WaitForAssets);
        }

        Impl->WorkItems.push_back(std::move(Item));
    });

    Impl->ThrottledEntities = ThrottledCount;
    // Only advancing steps move the throttle phase, so zero-dt refreshes (paused ticks, frames without a tick)
    // never change which entities a later tick evaluates.
    if (Advancing) {
        ++Impl->StepsExecuted;
    }
    Impl->StepDurationMs = StepTimer.ElapsedMs();
    Impl->StagesRun = StageBit(AnimationStage::Prepare);
}

// The per-entity finish stage, then (Evaluated: it ran this tick) notifies, bone sockets and the step statistics.
void AnimationEngine::Finish(AnimationFinishWorld TargetWorld, asset::AssetManager& Assets, core::JobSystem& Jobs) {
    core::Timer StageTimer;
    const bool Evaluated = RunItems(AnimationStage::Finish, TargetWorld, Jobs);
    u32 TotalJoints = 0;
    for (const EvaluationWorkItem& Item : Impl->WorkItems) {
        if (Item.Gone || !Evaluated) {
            continue;
        }
        TotalJoints += static_cast<u32>(Item.MeshRun->SkinningMatrices.size());
        for (AnimationNotifyMessage Notify : Item.State->LocalNotifies) {
            Notify.Source = TargetWorld.MakeRef(Item.Entity);
            TargetWorld.WriteMessage(std::move(Notify));
        }
    }

    // Bone sockets: where each BoneSocket child's bone is in its parent's own space, for world.sync_animated_transforms
    // to put between the parent and the child's Transform. Each child reads only its parent's pose, so the order is
    // free.
    TargetWorld.Each<world::BoneSocketComponent, world::ChildOfComponent>([&](world::EntityId AttachEntity,
                                                                              const world::BoneSocketComponent& Socket,
                                                                              const world::ChildOfComponent& ChildOf) {
        auto* SocketRun = TargetWorld.RuntimeOf<world::BoneSocketRuntimeComponent>(AttachEntity);
        if (SocketRun == nullptr) {
            return;
        }
        const world::EntityId HostEntity = TargetWorld.Resolve(ChildOf.Parent);
        const world::BoneSocketRuntimeComponent Placed = HostEntity.IsValid() && HostEntity != AttachEntity
            ? PlaceBoneSocket(
                  Impl->FindResolvedState(HostEntity),
                  FindModelSpaceMatrices(TargetWorld, HostEntity),
                  Assets,
                  Socket.SocketName
              )
            : world::BoneSocketRuntimeComponent{};
        *SocketRun = Placed;
    });

    Impl->LastEvaluatedEntities = Evaluated ? static_cast<u32>(Impl->WorkItems.size()) : 0u;
    Impl->LastThrottledEntities = Impl->ThrottledEntities;
    Impl->LastEvaluatedJoints = TotalJoints;
    Impl->LastSpringEntities = Impl->SpringEntities;
    Impl->LastSpringJoints = Impl->SpringJoints;
    Impl->LastSpringJointsOverBudget = Impl->SpringJointsOverBudget;
    Impl->StepDurationMs += StageTimer.ElapsedMs();
    Impl->LastStepDurationMs = Impl->StepDurationMs;
}

void AnimationEngine::ApplyRagdollWorldPoses(
    AnimationRagdollPoseWorld TargetWorld,
    asset::AssetManager& Assets,
    world::EntityId Entity,
    std::span<const RagdollLimbWorldPose> LimbPoses,
    bool WaitForAssets
) {
    if (!Impl || !Entity.IsValid() || LimbPoses.empty()) {
        return;
    }
    const auto* SkeletonMesh = TargetWorld.TryGet<SkinnedMeshComponent>(Entity);
    const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
    if (SkeletonMesh == nullptr || Transform == nullptr || SkeletonMesh->SkeletonAssetPath.empty()) {
        return;
    }

    EntityAnimationCache& State = Impl->CachesByEntity[Entity];
    // A ragdoll before the entity's first anim.prepare: its runtime components start here.
    if (TargetWorld.TryGet<AnimatorRuntimeComponent>(Entity) == nullptr) {
        TargetWorld.MatchRuntimeComponents<AnimatorRuntimeComponent>();
        if (auto* Started = TargetWorld.RuntimeOf<AnimatorRuntimeComponent>(Entity)) {
            *Started = MakeAnimatorRuntime(TargetWorld.TryGet<AnimatorComponent>(Entity));
        }
    }
    TargetWorld.MatchRuntimeComponents<SkinnedMeshRuntimeComponent>();
    auto* const RunPtr = TargetWorld.TryGet<AnimatorRuntimeComponent>(Entity);
    auto* const MeshRunPtr = TargetWorld.TryGet<SkinnedMeshRuntimeComponent>(Entity);
    if (RunPtr == nullptr || MeshRunPtr == nullptr) {
        return;
    }
    AnimatorRuntimeComponent& Run = *RunPtr;
    SkinnedMeshRuntimeComponent& MeshRun = *MeshRunPtr;
    if (State.CachedSkeletonPath != SkeletonMesh->SkeletonAssetPath || !State.SkeletonLease.IsValid()) {
        State.CachedSkeletonPath = SkeletonMesh->SkeletonAssetPath;
        State.SkeletonLease = WaitForAssets ? Assets.LoadSkeletonSync(SkeletonMesh->SkeletonAssetPath)
                                            : Assets.LoadSkeletonAsync(SkeletonMesh->SkeletonAssetPath);
    }
    if (!State.SkeletonLease.IsValid()) {
        return;
    }
    const asset::SkeletonAssetPtr SkeletonPtr = Assets.GetSkeleton(State.SkeletonLease);
    if (!SkeletonPtr || SkeletonPtr->Joints.empty()) {
        return;
    }

    const usize JointCount = SkeletonPtr->Joints.size();
    if (MeshRun.LocalPoses.size() != JointCount) {
        InitializeBindPose(*SkeletonPtr, MeshRun.LocalPoses);
    }
    MeshRun.ModelSpaceMatrices.resize(JointCount, core::Mat4{1.0f});
    MeshRun.SkinningMatrices.resize(JointCount, core::Mat4{1.0f});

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
        if (IsValidJointIndex(PIndex, JointCount)) {
            Self(Self, static_cast<usize>(PIndex));
            ParentModel = MeshRun.ModelSpaceMatrices[static_cast<usize>(PIndex)];
        }
        if (HasRagdollOverride[JIndex] != 0u) {
            MeshRun.ModelSpaceMatrices[JIndex] = OverrideModelMatrices[JIndex];
            const core::Mat4 LocalMatrix = glm::inverse(ParentModel) * OverrideModelMatrices[JIndex];
            MeshRun.LocalPoses[JIndex].Translation = core::Vec3{LocalMatrix[3]};
            MeshRun.LocalPoses[JIndex].Rotation = core::ExtractRotation(LocalMatrix);
        } else {
            MeshRun.ModelSpaceMatrices[JIndex] = ParentModel * MeshRun.LocalPoses[JIndex].ToMatrix();
        }
        MeshRun.SkinningMatrices[JIndex] =
            MeshRun.ModelSpaceMatrices[JIndex] * SkeletonPtr->Joints[JIndex].InverseBindMatrix;
        Visited[JIndex] = 2u;
    };

    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        EvaluateRagdollJoint(EvaluateRagdollJoint, JIndex);
    }

    Run.RagdollDriven = true;
    Run.BasePoses.clear();
    Run.ActiveState = LocomotionAnimationState::Ragdoll;
    Run.StateInitialized = true;
    Run.LocomotionState = LocomotionAnimationState::Ragdoll;
    Run.TargetState = LocomotionAnimationState::Ragdoll;
    Run.TargetCustomStateName.clear();
    Run.ActionStateName.clear();
}

core::Json AnimationEngine::Inspect() const {
    return core::Json{
        {"subsystem", "plana::anim::AnimationEngine"},
        {"steps_executed", Impl ? Impl->StepsExecuted : 0ULL},
        {"tracked_entities", Impl ? Impl->CachesByEntity.size() : 0ULL},
        {"cached_retarget_pairs", Impl ? Impl->RigPairs.size() : 0ULL},
        {"last_evaluated_entities", Impl ? Impl->LastEvaluatedEntities : 0u},
        {"last_throttled_entities", Impl ? Impl->LastThrottledEntities : 0u},
        {"last_evaluated_joints", Impl ? Impl->LastEvaluatedJoints : 0u},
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

namespace {

// What anim.pose handed the locomotion adjustments this tick and the adjustments' own state.
void AdjustmentsToJson(const AnimatorRuntimeComponent& Run, core::Json& Out) {
    Out["locomotion"] = {
        {"left_foot_locked", Run.Locomotion.LeftFoot.Locked},
        {"right_foot_locked", Run.Locomotion.RightFoot.Locked},
        {"lean_rad", {Run.Locomotion.LeanRad.x, Run.Locomotion.LeanRad.y}},
        {"stride_ratio", Run.Locomotion.StrideRatio},
        {"velocity_mps",
         {Run.Locomotion.PreviousVelocityMps.x,
          Run.Locomotion.PreviousVelocityMps.y,
          Run.Locomotion.PreviousVelocityMps.z}},
    };
    const LocomotionPoseOutput& PoseOutput = Run.PoseOutput;
    Out["pose_output"] = {
        {"clip_speed_mps", PoseOutput.ClipSpeedMps},
        {"clip_direction", {PoseOutput.ClipDirection.x, PoseOutput.ClipDirection.y}},
        {"uses_clip_contacts", PoseOutput.UsesClipContacts},
        {"clip_contacts", {PoseOutput.ClipContacts[0], PoseOutput.ClipContacts[1]}},
        {"pose_jump_count", PoseOutput.PoseJumpCount},
        {"captured_turn_lean", PoseOutput.CapturedTurnLean},
    };
}

// Cost parts of one motion matching frame; null when the frame was not available (infinite cost).
// Predicted points [x, z] and facing directions of a trajectory (character frame), past points when it has them.
core::Json TrajectoryToJson(const MotionTrajectoryQuery& Trajectory) {
    const auto Points = [](std::span<const core::Vec2> Values) {
        core::Json Out = core::Json::MakeArray();
        for (const core::Vec2& Value : Values) {
            Out.PushBack({Value.x, Value.y});
        }
        return Out;
    };
    core::Json Out = {
        {"positions_m", Points(Trajectory.PositionsM)},
        {"directions", Points(Trajectory.Directions)},
    };
    if (Trajectory.HasPast) {
        Out["past_positions_m"] = Points(Trajectory.PastPositionsM);
        Out["past_directions"] = Points(Trajectory.PastDirections);
    }
    return Out;
}

core::Json MotionCostBreakdownToJson(const MotionCostBreakdown& Breakdown) {
    if (!std::isfinite(Breakdown.Total())) {
        return nullptr;
    }
    return core::Json{
        {"total", Breakdown.Total()},
        {"foot_position", Breakdown.FootPosition},
        {"foot_velocity", Breakdown.FootVelocity},
        {"hips_velocity", Breakdown.HipsVelocity},
        {"trajectory_position", Breakdown.TrajectoryPosition},
        {"trajectory_direction", Breakdown.TrajectoryDirection},
        {"past_trajectory_position", Breakdown.PastTrajectoryPosition},
        {"past_trajectory_direction", Breakdown.PastTrajectoryDirection},
        {"gait_mismatch", Breakdown.GaitMismatch},
    };
}

}  // namespace

core::Json AnimationEngine::InspectEntity(const world::World& TargetWorld, world::EntityId Entity) const {
    if (!Impl || !TargetWorld.IsAlive(Entity)) {
        return core::Json{
            {"subsystem", "plana::anim::AnimationEngine"},
            {"alive", false},
        };
    }

    const EntityAnimationCache* DirectState = nullptr;
    if (const auto It = Impl->CachesByEntity.find(Entity); It != Impl->CachesByEntity.end()) {
        DirectState = &It->second;
    }
    const EntityAnimationCache* EffectiveState = Impl->FindResolvedState(Entity);
    // LeaderPose followers report the leader's carried state, like their evaluated pose.
    const world::EntityId StateEntity =
        (DirectState != nullptr && DirectState->LeaderEntity.IsValid() && EffectiveState != DirectState)
        ? DirectState->LeaderEntity
        : Entity;
    const auto* Run = TargetWorld.TryGet<AnimatorRuntimeComponent>(StateEntity);
    const auto* MeshRun = TargetWorld.TryGet<SkinnedMeshRuntimeComponent>(StateEntity);

    const auto ReadEntityName = [&](world::EntityId Id) -> std::string {
        const auto* EntityName = TargetWorld.TryGet<world::NameComponent>(Id);
        return (EntityName != nullptr) ? EntityName->Name : std::string{};
    };

    core::Json Out{
        {"subsystem", "plana::anim::AnimationEngine"},
        {"uuid", TargetWorld.GetUuid(Entity).ToString()},
        {"name", ReadEntityName(Entity)},
        {"has_runtime_state", EffectiveState != nullptr},
    };

    if (DirectState != nullptr && DirectState->LeaderEntity.IsValid()) {
        Out["leader_uuid"] = TargetWorld.GetUuid(DirectState->LeaderEntity).ToString();
        Out["leader_name"] = ReadEntityName(DirectState->LeaderEntity);
    }

    const auto* Animator = TargetWorld.TryGet<AnimatorComponent>(Entity);
    const auto* FootComponent = TargetWorld.TryGet<FootPlacementComponent>(Entity);
    const auto* FootRun = TargetWorld.TryGet<FootPlacementRuntimeComponent>(Entity);
    const auto* LookAtComponent = TargetWorld.TryGet<LookAtIkComponent>(Entity);
    const auto* HandComponent = TargetWorld.TryGet<HandIkComponent>(Entity);

    if (EffectiveState != nullptr && Run != nullptr) {
        Out["active_state"] = core::EnumName(Run->ActiveState);
        Out["active_custom_state"] = Run->ActiveCustomStateName;
        Out["active_clip"] = EffectiveState->LastActiveClipPath;
        Out["ragdoll_driven"] = Run->RagdollDriven;
        Out["state_local_time_sec"] = Run->StateLocalTimeSec;
        Out["skeleton_path"] = EffectiveState->CachedSkeletonPath;
        Out["avatar_path"] = EffectiveState->CachedAvatarPath;
        Out["evaluated_joint_count"] = MeshRun != nullptr ? MeshRun->SkinningMatrices.size() : 0U;
        Out["inertialization_active"] = Run->Inertialization.Active;
        AdjustmentsToJson(*Run, Out);
        const MotionMatchingState& Motion = Run->MotionMatching;
        Out["motion_matching"] = {
            {"database_frames", EffectiveState->MotionDatabaseFrames},
            {"active", Motion.Active},
            {"clip_index", Motion.ClipIndex},
            {"clip_time_sec", Motion.ClipTimeSec},
            {"last_cost", Motion.LastCost},
            {"jump_count", Motion.JumpCount},
            {"steady_gait_blend", Motion.SteadyGaitBlend},
            {"steady_gait_sec", Motion.SteadyGaitSec},
            {"source_switch_count", Motion.SourceSwitchCount},
            {"yaw_rate_rad_per_sec", Run->Trajectory.YawRateRadPerSec},
            {"trajectory", TrajectoryToJson(Run->Trajectory.Path)},
            {"last_query", TrajectoryToJson(Motion.LastQuery)},
            {"last_search",
             {
                 {"current", MotionCostBreakdownToJson(Motion.CurrentBreakdown)},
                 {"best", MotionCostBreakdownToJson(Motion.BestBreakdown)},
             }},
        };
        Out["mmd_rig"] = {
            {"ik_chains_solved", EffectiveState->MmdStats.IkChainsSolved},
            {"ik_chains_disabled", EffectiveState->MmdStats.IkChainsDisabled},
            {"appends_applied", EffectiveState->MmdStats.AppendsApplied},
            {"max_ik_error_m", EffectiveState->MmdStats.MaxIkErrorM},
        };

        core::Json BlendArray = core::Json::MakeArray();
        const usize BlendCount =
            std::min(EffectiveState->LastBlendWeights2D.size(), EffectiveState->LastBlendClips2D.size());
        for (usize Index = 0; Index < BlendCount; ++Index) {
            BlendArray.PushBack({
                {"clip", EffectiveState->LastBlendClips2D[Index]},
                {"weight", EffectiveState->LastBlendWeights2D[Index]},
            });
        }
        Out["blend_space_2d"] = std::move(BlendArray);

        if (EffectiveState->Avatar) {
            const std::span<const core::Mat4> ModelMatrices = FindModelSpaceMatrices(TargetWorld, Entity);
            core::Json MappedBones = core::Json::MakeObject();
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

        core::Json RetargetArray = core::Json::MakeArray();
        for (const auto& [ClipKey, Slot] : EffectiveState->GraphClipLeases) {
            if (Slot.CachedRigPair) {
                RetargetArray.PushBack({
                    {"clip", ClipKey},
                    {"source_skeleton", Slot.SourceSkeletonPath},
                    {"hips_height_scale", Slot.CachedRigPair->HipsHeightScale},
                    {"identity_pass_through", Slot.CachedRigPair->IsIdentityPassThrough},
                });
            }
        }
        Out["retarget_bindings"] = std::move(RetargetArray);

        core::Json MorphArray = core::Json::MakeArray();
        for (const ActiveMorphWeightEntry& Morph : FindActiveMorphWeights(TargetWorld, StateEntity)) {
            MorphArray.PushBack({
                {"mesh", Morph.MeshLogicalPath},
                {"name", Morph.MorphTargetName},
                {"index", Morph.MorphTargetIndex},
                {"weight", Morph.Weight},
            });
        }
        Out["active_morphs"] = std::move(MorphArray);

        const auto* SpringComponent = TargetWorld.TryGet<SpringBoneComponent>(Entity);
        const SpringBoneRig& SpringRig = EffectiveState->SpringRig;
        const auto* SpringRun = TargetWorld.TryGet<SpringBoneRuntimeComponent>(StateEntity);
        const SpringBoneSimState NoSimulation{};
        const SpringBoneSimState& SpringSim = SpringRun != nullptr ? SpringRun->Simulation : NoSimulation;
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

    if (Animator != nullptr && Run != nullptr) {
        Out["upper_body_layer"] = {
            {"action", Run->TargetUpperBodyAction},
            {"weight", Run->TargetUpperBodyWeight},
            {"one_shot", !Run->UpperBodyActionName.empty()},
            {"time_sec", Run->UpperBodyTimeSec},
        };
    }

    const bool FootActive = FootComponent != nullptr && FootComponent->Enabled && FootRun != nullptr && FootRun->Active;
    Out["ik_state"] = {
        {"foot_placement_active", FootActive},
        {"foot_ik_weight", FootActive ? FootRun->Weight : 0.0f},
        {"pelvis_height_offset_m", (FootRun != nullptr) ? FootRun->PelvisHeightOffsetM : 0.0f},
        {"look_at_enabled", LookAtComponent != nullptr && LookAtComponent->Enabled},
        {"look_at_weight", (LookAtComponent != nullptr) ? LookAtComponent->Weight : 0.0f},
        {"hand_ik_enabled", HandComponent != nullptr && HandComponent->Enabled},
        {"hand_ik_weight", (HandComponent != nullptr) ? HandComponent->Weight : 0.0f},
    };

    return Out;
}

}  // namespace plana::anim
