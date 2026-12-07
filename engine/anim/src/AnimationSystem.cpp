#include "plana/anim/AnimationSystem.h"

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

// This tick's animation requests, the last one per entity (keyed by EntityId::Pack64).
struct TickRequests {
    std::unordered_map<u64, AnimationExternalDriveRequest> Drives;
    std::unordered_map<u64, std::string> Actions;
    std::unordered_map<u64, AnimationUpperBodyActionRequest> UpperBodyActions;
    std::unordered_map<u64, LocomotionAnimationState> Postures;
    std::unordered_map<u64, AnimationMovementRequest> Movements;
};

TickRequests TakeTickRequests(world::World& TargetWorld) {
    TickRequests Out;
    // External clock drives of this tick, the last one per entity. Every step takes them (a paused tick too, which the
    // driver also sends for), so none waits for a later step.
    for (AnimationExternalDriveRequest& Drive : TargetWorld.TakeRequests<AnimationExternalDriveRequest>()) {
        const u64 Key = TargetWorld.Resolve(Drive.Target).Pack64();
        Out.Drives.insert_or_assign(Key, std::move(Drive));
    }
    // One-shot actions of this tick, the last one per entity.
    for (AnimationActionRequest& Action : TargetWorld.TakeRequests<AnimationActionRequest>()) {
        Out.Actions.insert_or_assign(TargetWorld.Resolve(Action.Target).Pack64(), std::move(Action.StateName));
    }
    for (AnimationUpperBodyActionRequest& Action : TargetWorld.TakeRequests<AnimationUpperBodyActionRequest>()) {
        const u64 Key = TargetWorld.Resolve(Action.Target).Pack64();
        Out.UpperBodyActions.insert_or_assign(Key, std::move(Action));
    }
    // Physics posture and movement of this tick, the last one per entity.
    for (const AnimationPostureRequest& Posture : TargetWorld.TakeRequests<AnimationPostureRequest>()) {
        Out.Postures.insert_or_assign(TargetWorld.Resolve(Posture.Target).Pack64(), Posture.Posture);
    }
    for (const AnimationMovementRequest& Movement : TargetWorld.TakeRequests<AnimationMovementRequest>()) {
        const u64 Key = TargetWorld.Resolve(Movement.Target).Pack64();
        Out.Movements.insert_or_assign(Key, Movement);
    }
    return Out;
}

// Applies the entity's requests of this tick to its carried state; returns whether an external clock drives it.
bool ApplyTickRequests(
    TickRequests& Requests,
    world::EntityId Entity,
    const AnimatorComponent* Animator,
    bool Advancing,
    AnimatorRuntimeComponent& Run
) {
    if (const auto Posture = Requests.Postures.find(Entity.Pack64()); Posture != Requests.Postures.end()) {
        Run.LocomotionState = Posture->second;
    }
    if (const auto Movement = Requests.Movements.find(Entity.Pack64()); Movement != Requests.Movements.end()) {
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
        const auto Sent = Requests.Drives.find(Entity.Pack64());
        if (Sent != Requests.Drives.end()) {
            Run.ExternalClipPath = std::move(Sent->second.ClipPath);
            Run.ExternalTimeSec = Sent->second.TimeSec;
            if (Sent->second.Cut) {
                ResetSpringBoneSimulation(Run.SpringSim);
            }
        }
        const bool DriveSent = Sent != Requests.Drives.end();
        if (Advancing) {
            Run.ExternalDriveApplied = DriveSent;
        }
        ExternalDrive = DriveSent || Run.ExternalDriveApplied;

        if (const auto Action = Requests.Actions.find(Entity.Pack64()); Action != Requests.Actions.end()) {
            Run.ActionRestart = Action->second == Run.ActionStateName;
            Run.ActionStateName = std::move(Action->second);
        }
        if (const auto Upper = Requests.UpperBodyActions.find(Entity.Pack64());
            Upper != Requests.UpperBodyActions.end()) {
            Run.UpperBodyActionName = std::move(Upper->second.ActionName);
            Run.UpperBodyActionWeight = Upper->second.Weight;
            Run.UpperBodyTimeSec = 0.0f;
            Run.ActiveUpperBodyAction.clear();
        }
        ResolveTargetState(*Animator, Run);
    }
    return ExternalDrive;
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

    // Entities whose pose another entity reads this tick (a MasterPose follower, a bone socket): evaluated even when
    // hidden. Sorted.
    void CollectRequiredPoseEntities(world::World& TargetWorld) {
        RequiredPoseEntities.clear();
        TargetWorld.EachDeterministic<SkeletalMeshComponent>([&](world::EntityId Entity,
                                                                 const SkeletalMeshComponent& SkeletonMesh) {
            if (SkeletonMesh.Visible && SkeletonMesh.MasterPose.IsSet()) {
                const world::EntityId MasterEntity = TargetWorld.Resolve(SkeletonMesh.MasterPose);
                if (MasterEntity.IsValid() && MasterEntity != Entity) {
                    RequiredPoseEntities.push_back(MasterEntity.Pack64());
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
                RequiredPoseEntities.push_back(HostEntity.Pack64());
            }
        });
        std::ranges::sort(RequiredPoseEntities);
    }

    // SpringBone secondary physics is opt-in per entity (SpringBoneComponent) and needs cooked avatar spring data. Rig
    // (re)builds allocate here on the main thread, never inside the jobs. Returns whether the entity simulates it.
    bool PrepareSpringRig(
        const SpringBoneComponent* SpringComponent,
        const asset::SkeletonAssetPtr& SkeletonPtr,
        EntityAnimationRuntimeState& State,
        AnimatorRuntimeComponent& Run
    ) {
        const bool SpringActive = SpringComponent != nullptr && SpringComponent->Enabled &&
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
            PrepareSpringBoneSimulation(State.SpringRig, Run.SpringSim);
            SpringJoints += static_cast<u32>(State.SpringRig.SimJoints.size());
            SpringJointsOverBudget += State.SpringRig.JointsOverBudget;
        } else if (Run.SpringSim.SimInitialized) {
            // Disabled at runtime: forget the swing so re-enabling restarts from the animated pose.
            ResetSpringBoneSimulation(Run.SpringSim);
        }
        return SpringActive;
    }

    // Distant crowd animation update throttling (never throttles RootMotion or Ragdoll): true when the entity skips
    // this tick (its time adds up for the tick it runs); OutEffectiveDeltaSec is the time it advances by when it runs.
    bool SkipThrottled(
        world::EntityId Entity,
        AnimatorRuntimeComponent& Run,
        const AnimatorComponent* Animator,
        const world::TransformComponent* TransformComponent,
        f32 DeltaSec,
        f32& OutEffectiveDeltaSec
    ) {
        bool GraphExtractsRootMotion = false;
        if (Animator != nullptr && Run.TargetState != LocomotionAnimationState::Grounded) {
            if (const AnimationGraphProfile* Profile = Graphs.FindProfile(Animator->AnimationGraphProfile)) {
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
            !Run.ModelSpaceMatrices.empty() && !Run.RagdollDriven &&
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
        EntityAnimationRuntimeState& State,
        EvaluationWorkItem& Item,
        const asset::SkeletonAssetPtr& SkeletonPtr,
        const AnimatorRuntimeComponent& Run,
        const AnimatorComponent* Animator,
        bool WaitForAssets
    ) {
        Item.GraphProfile = Graphs.FindProfile(Animator->AnimationGraphProfile);

        if (Animator->Mode == AnimationPlaybackMode::SingleClip) {
            Item.SingleClip = ResolveClipWithRetarget(
                Assets,
                State.SingleClipLease,
                Animator->ClipAssetPath,
                *SkeletonPtr,
                State.Avatar.get(),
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
                            State.Avatar.get(),
                            WaitForAssets
                        ),
                        .VelocityLocal = Sample.VelocityLocal,
                        .PlaybackScale = Sample.PlaybackScale,
                    }
                );
            }
            ResolveMotionMatching(Assets, State, Item, *SkeletonPtr, WaitForAssets);
            ResolveTurnAround(Assets, State, Item, *SkeletonPtr, WaitForAssets);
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
                        State.Avatar.get(),
                        WaitForAssets
                    );
                    Item.ActiveStateLooping = StIt->second.Looping;
                    Item.ActiveStateExtractsRootMotion = StIt->second.ExtractRootMotion;
                    Item.ActiveStateOnFinish = StIt->second.OnFinishState;
                    Item.MovingStateSpeedMps = StIt->second.MovingSpeedMps;
                    Item.FallStartSec = StIt->second.FallStartSec;
                    for (const std::string& ClipPath : StIt->second.MovingClips) {
                        Item.MovingStateClips.push_back(ResolveClipWithRetarget(
                            Assets,
                            State.GraphClipLeases[ClipPath],
                            ClipPath,
                            *SkeletonPtr,
                            State.Avatar.get(),
                            WaitForAssets
                        ));
                    }
                } else if (
                    Run.TargetState == LocomotionAnimationState::CustomState && !Animator->OverrideClipPath.empty()
                ) {
                    Item.ActiveStateClip = ResolveClipWithRetarget(
                        Assets,
                        State.OverrideClipLease,
                        Animator->OverrideClipPath,
                        *SkeletonPtr,
                        State.Avatar.get(),
                        WaitForAssets
                    );
                    Item.ActiveStateLooping = true;
                    Item.ActiveStateExtractsRootMotion = false;
                }
            }
        }
        ReportMissingGraphProfile(Graphs, *Animator, Item.Entity, State);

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
                Item.UpperLayerClip = ResolveClipWithRetarget(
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

    // Points the work item at its entity's components again (a system between two stages may have added or removed
    // components, moving them); marks it Gone when the entity or its animation components are no longer there.
    void BindWorkItem(world::World& TargetWorld, EvaluationWorkItem& Item) {
        if (Item.Gone) {
            return;
        }
        const world::EntityId Entity = Item.Entity;
        const auto StateIt = RuntimeStates.find(Entity.Pack64());
        auto* const Mesh = TargetWorld.IsAlive(Entity) ? TargetWorld.TryGet<SkeletalMeshComponent>(Entity) : nullptr;
        auto* const Carried =
            Mesh != nullptr ? TargetWorld.TryGet<AnimatorRuntimeComponent>(AnimationWrite, Entity) : nullptr;
        AnimatorComponent* Animator = nullptr;
        if (Carried != nullptr && StateIt != RuntimeStates.end() && Item.Animator != nullptr) {
            Animator =
                Item.ExternalDrive ? &StateIt->second.DrivenAnimator : TargetWorld.TryGet<AnimatorComponent>(Entity);
        }
        if (Carried == nullptr || StateIt == RuntimeStates.end() || (Item.Animator != nullptr && Animator == nullptr)) {
            Item.Gone = true;
            Item.State = nullptr;
            Item.Carried = nullptr;
            return;
        }
        Item.State = &StateIt->second;
        Item.Carried = Carried;
        Item.SkeletonMesh = Mesh;
        Item.Animator = Animator;
        Item.FootComponent = TargetWorld.TryGet<FootPlacementComponent>(Entity);
        Item.FootRun = std::as_const(TargetWorld).TryGet<FootPlacementRuntimeComponent>(Entity);
        Item.FootLock = TargetWorld.TryGet<FootLockComponent>(Entity);
        Item.Lean = TargetWorld.TryGet<LocomotionLeanComponent>(Entity);
        Item.StrideWarping = TargetWorld.TryGet<StrideWarpingComponent>(Entity);
        Item.Landing = TargetWorld.TryGet<LandingAbsorptionComponent>(Entity);
        Item.Crouch = TargetWorld.TryGet<CrouchPoseComponent>(Entity);
        Item.LookAtComponent = TargetWorld.TryGet<LookAtIkComponent>(Entity);
        Item.HandComponent = TargetWorld.TryGet<HandIkComponent>(Entity);
        Item.Expression = std::as_const(TargetWorld).TryGet<ExpressionComponent>(Entity);
        if (Item.SpringComponent != nullptr) {
            Item.SpringComponent = TargetWorld.TryGet<SpringBoneComponent>(Entity);
        }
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
    TargetWorld.RegisterComponent<FootPlacementRuntimeComponent>();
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
    TargetWorld.RegisterComponent<AnimatorRuntimeComponent>();
    TargetWorld.RegisterRequest<AnimationActionRequest>();
    TargetWorld.RegisterRequest<AnimationUpperBodyActionRequest>();
    TargetWorld.RegisterRequest<AnimationExternalDriveRequest>();
    TargetWorld.RegisterRequest<AnimationPostureRequest>();
    TargetWorld.RegisterRequest<AnimationMovementRequest>();
}

void AnimationSystem::BindWorldLifecycle(world::World& TargetWorld) {
    if (!Impl) {
        return;
    }
    Impl->PoseWorld = &TargetWorld;
    Impl->WorldDestroyedSub = TargetWorld.AddDespawnHook(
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
    for (const AnimationStageSystem& Stage : AnimationStageOrder) {
        RunStage(Stage.Stage, TargetWorld, Assets, Jobs, DeltaSec, WaitForAssets);
    }
}

void AnimationSystem::RunStage(
    AnimationStage Stage,
    world::World& TargetWorld,
    asset::AssetManager& Assets,
    core::JobSystem& Jobs,
    f32 DeltaSec,
    bool WaitForAssets
) {
    if (Stage == AnimationStage::Prepare) {
        PrepareStage(TargetWorld, Assets, DeltaSec, WaitForAssets);
        Impl->StagesRun = StageBit(AnimationStage::Prepare);
        return;
    }
    // Each stage continues the work of the one before it this tick; a disabled stage stops the ones after it, except
    // the adjust stage: without it the base pose is shown as sampled (the finish stage still builds its matrices).
    const AnimationStage Needed = Stage == AnimationStage::Finish ? AnimationStage::Pose : PreviousStage(Stage);
    const bool Ready = (Impl->StagesRun & StageBit(Needed)) != 0u && &TargetWorld == Impl->PoseWorld;
    core::Timer StageTimer;
    if (Ready) {
        PLANA_PROFILE_SCOPE("AnimationSystem::RunStage");
        for (EvaluationWorkItem& Item : Impl->WorkItems) {
            Impl->BindWorkItem(TargetWorld, Item);
        }
        void (*PerItem)(EvaluationWorkItem&) = nullptr;
        switch (Stage) {
            case AnimationStage::Prepare:
                return;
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
    }
    if (Stage == AnimationStage::Finish) {
        FinishStage(TargetWorld, Assets, Ready);
    }
    Impl->StepDurationMs += StageTimer.ElapsedMs();
}

void AnimationSystem::PrepareStage(
    world::World& TargetWorld,
    asset::AssetManager& Assets,
    f32 DeltaSec,
    bool WaitForAssets
) {
    PLANA_PROFILE_SCOPE("AnimationSystem::PrepareStage");
    core::Timer StepTimer;
    Impl->StepDeltaSec = DeltaSec;

    Impl->PoseWorld = &TargetWorld;
    Impl->PoseAssets = &Assets;
    Impl->WorkItems.clear();
    Impl->CollectRequiredPoseEntities(TargetWorld);
    u32 ThrottledCount = 0;

    // Every SkeletalMesh entity carries its animation state in an AnimatorRuntimeComponent. Add the missing ones
    // before any pointer into that pool is taken (the work items below hold them while the jobs run).
    std::vector<world::EntityId> MissingCarried;
    TargetWorld.EachDeterministic<SkeletalMeshComponent>([&](world::EntityId Entity, const SkeletalMeshComponent&) {
        if (TargetWorld.TryGet<AnimatorRuntimeComponent>(Entity) == nullptr) {
            MissingCarried.push_back(Entity);
        }
    });
    for (const world::EntityId Entity : MissingCarried) {
        TargetWorld.AddOrReplace<AnimatorRuntimeComponent>(
            AnimationWrite,
            Entity,
            MakeAnimatorRuntime(TargetWorld.TryGet<AnimatorComponent>(Entity))
        );
    }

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

    TargetWorld.EachDeterministic<SkeletalMeshComponent>([&](world::EntityId Entity,
                                                             SkeletalMeshComponent& SkeletonMesh) {
        EntityAnimationRuntimeState& State = Impl->RuntimeStates[Entity.Pack64()];
        auto* Animator = TargetWorld.TryGet<AnimatorComponent>(Entity);
        auto* const CarriedPtr = TargetWorld.TryGet<AnimatorRuntimeComponent>(AnimationWrite, Entity);
        if (CarriedPtr == nullptr) {
            return;
        }
        AnimatorRuntimeComponent& Run = *CarriedPtr;
        const bool ExternalDrive = ApplyTickRequests(Requests, Entity, Animator, Advancing, Run);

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
            State.DrivenAnimator.ClipAssetPath = Run.ExternalClipPath;
            State.DrivenAnimator.Looping = false;
            State.DrivenAnimator.Playing = false;
            Run.CurrentTimeSec = Run.ExternalTimeSec;
            Animator = &State.DrivenAnimator;
        }

        // SpringBone secondary physics is opt-in per entity (SpringBoneComponent) and needs cooked
        // avatar spring data. Rig (re)builds allocate here on the main thread, never inside the jobs.
        const auto* SpringComponent = TargetWorld.TryGet<SpringBoneComponent>(Entity);
        const bool SpringActive = Impl->PrepareSpringRig(SpringComponent, SkeletonPtr, State, Run);

        f32 EffectiveDeltaSec = DeltaSec;
        if (Impl->SkipThrottled(Entity, Run, Animator, TransformComponent, DeltaSec, EffectiveDeltaSec)) {
            ++ThrottledCount;
            return;
        }

        EvaluationWorkItem Item{};
        Item.Entity = Entity;
        Item.EffectiveDeltaSec = EffectiveDeltaSec;
        Item.SkeletonMesh = &SkeletonMesh;
        Item.Animator = Animator;
        Item.ExternalDrive = ExternalDrive;
        Item.FootComponent = TargetWorld.TryGet<FootPlacementComponent>(Entity);
        Item.FootRun = std::as_const(TargetWorld).TryGet<FootPlacementRuntimeComponent>(Entity);
        Item.FootLock = TargetWorld.TryGet<FootLockComponent>(Entity);
        Item.Lean = TargetWorld.TryGet<LocomotionLeanComponent>(Entity);
        Item.StrideWarping = TargetWorld.TryGet<StrideWarpingComponent>(Entity);
        Item.Landing = TargetWorld.TryGet<LandingAbsorptionComponent>(Entity);
        Item.Crouch = TargetWorld.TryGet<CrouchPoseComponent>(Entity);
        Item.LookAtComponent = TargetWorld.TryGet<LookAtIkComponent>(Entity);
        Item.HandComponent = TargetWorld.TryGet<HandIkComponent>(Entity);
        Item.Expression = std::as_const(TargetWorld).TryGet<ExpressionComponent>(Entity);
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
            Impl->ResolveAnimatorClips(Assets, State, Item, SkeletonPtr, Run, Animator, WaitForAssets);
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
}

// After the per-entity finish stage (Evaluated: it ran this tick): notifies, bone sockets and the step statistics.
void AnimationSystem::FinishStage(world::World& TargetWorld, asset::AssetManager& Assets, bool Evaluated) {
    constexpr usize MaxQueuedNotifies = 2048u;
    u32 TotalJoints = 0;
    for (const EvaluationWorkItem& Item : Impl->WorkItems) {
        if (Item.Gone || !Evaluated) {
            continue;
        }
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

    Impl->LastEvaluatedEntities = Evaluated ? static_cast<u32>(Impl->WorkItems.size()) : 0u;
    Impl->LastThrottledEntities = Impl->ThrottledEntities;
    Impl->LastEvaluatedJoints = TotalJoints;
    Impl->LastSpringEntities = Impl->SpringEntities;
    Impl->LastSpringJoints = Impl->SpringJoints;
    Impl->LastSpringJointsOverBudget = Impl->SpringJointsOverBudget;
    Impl->LastStepDurationMs = Impl->StepDurationMs;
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
    if (TargetWorld.TryGet<AnimatorRuntimeComponent>(Entity) == nullptr) {
        TargetWorld.AddOrReplace<AnimatorRuntimeComponent>(
            AnimationWrite,
            Entity,
            MakeAnimatorRuntime(TargetWorld.TryGet<AnimatorComponent>(Entity))
        );
    }
    AnimatorRuntimeComponent& Run = *TargetWorld.TryGet<AnimatorRuntimeComponent>(AnimationWrite, Entity);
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
        if (IsValidJointIndex(PIndex, JointCount)) {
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
    Run.LocomotionState = LocomotionAnimationState::Ragdoll;
    Run.TargetState = LocomotionAnimationState::Ragdoll;
    Run.TargetCustomStateName.clear();
    Run.ActionStateName.clear();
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
    const auto* Run = PoseWorld.TryGet<AnimatorRuntimeComponent>(Owner);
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
    // that run before the animation systems see the same avatar. The AssetManager avatar cache owns the returned data.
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
    auto* Run = TargetWorld.TryGet<AnimatorRuntimeComponent>(AnimationWrite, Entity);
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

namespace {

// What anim.pose handed the locomotion adjustments this tick and the adjustments' own state.
void AdjustmentsToJson(const AnimatorRuntimeComponent& Run, nlohmann::json& Out) {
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
nlohmann::json TrajectoryToJson(const MotionTrajectoryQuery& Trajectory) {
    const auto Points = [](std::span<const core::Vec2> Values) {
        nlohmann::json Out = nlohmann::json::array();
        for (const core::Vec2& Value : Values) {
            Out.push_back({Value.x, Value.y});
        }
        return Out;
    };
    nlohmann::json Out = {
        {"positions_m", Points(Trajectory.PositionsM)},
        {"directions", Points(Trajectory.Directions)},
    };
    if (Trajectory.HasPast) {
        Out["past_positions_m"] = Points(Trajectory.PastPositionsM);
        Out["past_directions"] = Points(Trajectory.PastDirections);
    }
    return Out;
}

nlohmann::json MotionCostBreakdownToJson(const MotionCostBreakdown& Breakdown) {
    if (!std::isfinite(Breakdown.Total())) {
        return nullptr;
    }
    return nlohmann::json{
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
    const auto* Run = TargetWorld.TryGet<AnimatorRuntimeComponent>(StateEntity);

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
        Out["evaluated_joint_count"] = EffectiveState->SkinningMatrices.size();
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
