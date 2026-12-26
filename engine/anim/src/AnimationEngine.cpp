#include "plana/anim/AnimationEngine.h"

#include <limits>
#include <map>
#include <set>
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

struct TickRequests {
    std::map<world::EntityId, AnimationExternalDriveRequest> Drives;
    std::map<world::EntityId, core::StringId> Actions;
    std::map<world::EntityId, AnimationUpperBodyActionRequest> UpperBodyActions;
};

TickRequests TakeTickRequests(AnimationPrepareWorld TargetWorld) {
    TickRequests Out;
    for (AnimationExternalDriveRequest& Drive : TargetWorld.TakeRequests<AnimationExternalDriveRequest>()) {
        const world::EntityId Key = TargetWorld.Resolve(Drive.Target);
        Out.Drives.insert_or_assign(Key, std::move(Drive));
    }
    for (const AnimationActionRequest& Action : TargetWorld.TakeRequests<AnimationActionRequest>()) {
        Out.Actions.insert_or_assign(TargetWorld.Resolve(Action.Target), Action.StateName);
    }
    for (const AnimationUpperBodyActionRequest& Action : TargetWorld.TakeRequests<AnimationUpperBodyActionRequest>()) {
        const world::EntityId Key = TargetWorld.Resolve(Action.Target);
        Out.UpperBodyActions.insert_or_assign(Key, Action);
    }
    return Out;
}

[[nodiscard]] bool HasState(
    const AnimationGraph* Graph,
    const AnimationGraphPlayerComponent* GraphPlayer,
    core::StringId StateName
) {
    return Graph == nullptr || StateName.IsEmpty() || Graph->StateClips.contains(StateName) ||
        GraphPlayer->OverrideClipPath.IsSet();
}

[[nodiscard]] bool CanPlayAction(
    const AnimationGraph* Graph,
    const AnimationGraphPlayerComponent* GraphPlayer,
    core::StringId StateName
) {
    if (HasState(Graph, GraphPlayer, StateName)) {
        return true;
    }
    PLANA_LOG_WARN(
        "AnimationActionRequest ignored: animation graph '{}' has no state '{}'",
        GraphPlayer->Graph.GetPath(),
        StateName.GetText()
    );
    return false;
}

[[nodiscard]] bool IsClipPath(core::StringId UpperBodyAction) {
    return UpperBodyAction.GetText().contains('/');
}

[[nodiscard]] bool HasUpperBodyLayer(const AnimationGraph* Graph, core::StringId ActionName) {
    return ActionName.IsEmpty() || IsClipPath(ActionName) ||
        (Graph != nullptr && Graph->UpperBodyLayers.contains(ActionName));
}

[[nodiscard]] bool CanPlayUpperBodyAction(const AnimationGraph* Graph, core::StringId ActionName) {
    if (HasUpperBodyLayer(Graph, ActionName)) {
        return true;
    }
    PLANA_LOG_WARN(
        "AnimationUpperBodyActionRequest ignored: '{}' is neither a clip path nor an upper body layer of the entity's "
        "animation graph",
        ActionName.GetText()
    );
    return false;
}

void WarnUnknownGraphNames(
    const AnimatorComponent* Animator,
    const AnimationGraphPlayerComponent* GraphPlayer,
    const AnimationGraph* Graph,
    std::set<std::string>& ReportedNames
) {
    const std::string_view GraphPath = GraphPlayer != nullptr ? GraphPlayer->Graph.GetPath() : std::string_view();
    const auto WarnOnce = [&](std::string_view Field, core::StringId Name, std::string_view Wanted) {
        if (ReportedNames.insert(std::format("{} {} {}", GraphPath, Field, Name.GetText())).second) {
            PLANA_LOG_WARN(
                "{} '{}' plays nothing: animation graph '{}' has no {}",
                Field,
                Name.GetText(),
                GraphPath,
                Wanted
            );
        }
    };
    if (GraphPlayer != nullptr && !HasState(Graph, GraphPlayer, GraphPlayer->CustomStateName)) {
        WarnOnce("AnimationGraphPlayer custom_state_name", GraphPlayer->CustomStateName, "such state");
    }
    if (Animator != nullptr && !HasUpperBodyLayer(Graph, Animator->UpperBodyAction)) {
        WarnOnce("Animator upper_body_action", Animator->UpperBodyAction, "such upper body layer");
    }
}

bool ApplyTickRequests(
    TickRequests& Requests,
    world::EntityId Entity,
    const AnimatorComponent* Animator,
    const AnimationGraphPlayerComponent* GraphPlayer,
    const AnimationGraph* Graph,
    LocomotionAnimationState Posture,
    bool Advancing,
    AnimatorRuntimeComponent& Run,
    SpringBoneRuntimeComponent* SpringRun
) {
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
        // A paused tick keeps the last drive, so the frames drawn until the next tick show the same pose.
        if (Advancing || DriveSent) {
            Run.ExternalDriveApplied = DriveSent;
        }
        ExternalDrive = Run.ExternalDriveApplied;

        if (const auto Action = Requests.Actions.find(Entity);
            Action != Requests.Actions.end() && CanPlayAction(Graph, GraphPlayer, Action->second)) {
            Run.ActionRestart = Action->second == Run.ActionStateName;
            Run.ActionStateName = Action->second;
            Run.ActionInAir = Posture == LocomotionAnimationState::Jumping;
        }
        if (const auto Upper = Requests.UpperBodyActions.find(Entity);
            Upper != Requests.UpperBodyActions.end() && CanPlayUpperBodyAction(Graph, Upper->second.ActionName)) {
            Run.UpperBodyActionName = Upper->second.ActionName;
            Run.UpperBodyActionWeight = Upper->second.Weight;
            Run.UpperBodyTimeSec = 0.0f;
            Run.ActiveUpperBodyAction = {};
        }
        ResolveTargetState(*Animator, GraphPlayer, Posture, Run);
    }
    return ExternalDrive;
}

}  // namespace

namespace {

struct StepStats {
    u32 EvaluatedEntities = 0;
    u32 ThrottledEntities = 0;
    u32 EvaluatedJoints = 0;
    u32 SpringEntities = 0;
    u32 SpringJoints = 0;
    u32 SpringJointsOverBudget = 0;
    f64 DurationMs = 0.0;
};

// Null until the skeleton is loaded.
[[nodiscard]] asset::SkeletonAssetPtr LoadSkeleton(
    asset::AssetManager& Assets,
    asset::SkeletonLease& Lease,
    std::string& LoadedPath,
    const std::string& Path,
    bool WaitForAssets
) {
    const asset::AssetLoadState LoadState =
        Lease.HoldsSlot() ? Assets.GetState(Lease.Get()) : asset::AssetLoadState::Unloaded;
    if (LoadedPath != Path || LoadState == asset::AssetLoadState::Unloaded) {
        LoadedPath = Path;
        Lease = WaitForAssets ? Assets.LoadSkeletonSync(Path) : Assets.LoadSkeletonAsync(Path);
    } else if (WaitForAssets && LoadState == asset::AssetLoadState::Loading) {
        Assets.Wait(Lease.Get());
    }
    return Lease.HoldsSlot() ? Assets.GetSkeleton(Lease.Get()) : nullptr;
}

[[nodiscard]] const AnimationStateClipDescription* FindTargetStateClip(
    const AnimationGraph& Graph,
    const AnimatorRuntimeComponent& Run
) {
    if (Run.TargetState == LocomotionAnimationState::Grounded) {
        return nullptr;
    }
    const auto Found = Graph.StateClips.find(GraphStateKey(Run.TargetState, Run.TargetCustomStateName));
    return Found != Graph.StateClips.end() ? &Found->second : nullptr;
}

void UseStateClips(EvaluationWorkItem& Item, const ResolvedGraphClips& Clips, const AnimatorRuntimeComponent& Run) {
    if (Run.TargetState != LocomotionAnimationState::Grounded) {
        const auto Target = Clips.StateClips.find(GraphStateKey(Run.TargetState, Run.TargetCustomStateName));
        if (Target != Clips.StateClips.end()) {
            const ResolvedStateClips& State = Target->second;
            Item.StateSettings = State.Settings;
            Item.ActiveStateClip = State.Clip;
            Item.AirStateClip = State.AirClip;
            Item.MovingStateClips = State.MovingClips;
            Item.MovingAirClips = State.MovingAirClips;
        }
    }
    const auto Landing = Clips.StateClips.find(
        Run.LandingTimeSec >= 0.0f ? Run.LandingStateKey : GraphStateKey(Run.ActiveState, Run.ActiveCustomStateName)
    );
    if (Landing != Clips.StateClips.end() && Landing->second.Settings->LandClipPath.IsSet()) {
        const ResolvedStateClips& State = Landing->second;
        Item.LandingSettings = State.Settings;
        Item.LandClip = State.LandClip;
        Item.MovingLandClips = State.MovingLandClips;
    }
}

template <typename WorldType>
void BindPoseSettings(const WorldType& TargetWorld, EvaluationWorkItem& Item) {
    const world::EntityId Entity = Item.Entity;
    Item.FootComponent = TargetWorld.template TryGet<FootPlacementComponent>(Entity);
    Item.FootRun = TargetWorld.template TryGet<FootPlacementRuntimeComponent>(Entity);
    Item.Input = &LocomotionInputOr(TargetWorld.template TryGet<LocomotionInputRuntimeComponent>(Entity));
    Item.FootLock = TargetWorld.template TryGet<FootLockComponent>(Entity);
    Item.Lean = TargetWorld.template TryGet<LocomotionLeanComponent>(Entity);
    Item.StrideWarping = TargetWorld.template TryGet<StrideWarpingComponent>(Entity);
    Item.Landing = TargetWorld.template TryGet<LandingAbsorptionComponent>(Entity);
    Item.Crouch = TargetWorld.template TryGet<CrouchPoseComponent>(Entity);
    Item.LookAtComponent = TargetWorld.template TryGet<LookAtIkComponent>(Entity);
    Item.HandComponent = TargetWorld.template TryGet<HandIkComponent>(Entity);
    Item.Expression = TargetWorld.template TryGet<ExpressionComponent>(Entity);
}

// The entity whose pose this mesh shows instead of its own; invalid when it has no leader or their skeletons differ.
[[nodiscard]] world::EntityId FindPoseLeader(
    const AnimationPrepareWorld& TargetWorld,
    const asset::AssetManager& Assets,
    world::EntityId Entity,
    const SkinnedMeshComponent& Mesh
) {
    const auto* Follower = TargetWorld.TryGet<LeaderPoseComponent>(Entity);
    const world::EntityId Leader =
        Follower != nullptr && Follower->Leader.IsSet() ? TargetWorld.Resolve(Follower->Leader) : world::EntityId{};
    if (!Leader.IsValid() || Leader == Entity) {
        return {};
    }
    const auto* LeaderMesh = TargetWorld.TryGet<SkinnedMeshComponent>(Leader);
    if (!Mesh.SkeletonAssetPath.IsSet() || LeaderMesh == nullptr || !LeaderMesh->SkeletonAssetPath.IsSet()) {
        return Leader;
    }
    const std::string Cooked = Assets.ResolveCookedPath(Mesh.SkeletonAssetPath.GetPath());
    const std::string LeaderCooked = Assets.ResolveCookedPath(LeaderMesh->SkeletonAssetPath.GetPath());
    const bool Differ = !Cooked.empty() && !LeaderCooked.empty() && Cooked != LeaderCooked;
    return Differ ? world::EntityId{} : Leader;
}

[[nodiscard]] f32 MeasureSkeletonSize(const asset::SkeletonAssetData& Skeleton) {
    std::vector<core::Mat4> BindMatrices;
    asset::ComputeSkeletonBindModelMatrices(Skeleton, BindMatrices);
    core::Vec3 Min{std::numeric_limits<f32>::max()};
    core::Vec3 Max{std::numeric_limits<f32>::lowest()};
    for (const core::Mat4& Bind : BindMatrices) {
        Min = glm::min(Min, core::Vec3{Bind[3]});
        Max = glm::max(Max, core::Vec3{Bind[3]});
    }
    const core::Vec3 Size = Max - Min;
    return std::max({Size.x, Size.y, Size.z});
}

}  // namespace

// What the stages of one tick hand on to each other. Prepare starts it anew.
struct TickWork {
    f32 DeltaSec = 0.0f;
    AnimationWorldState State;
    std::optional<AnimationViewer> Viewer;
    SpringBoneTuningParams SpringTuning{};
    u64 SpringTuningRevision = 0;
    std::vector<EvaluationWorkItem> Items;
    std::vector<world::EntityId> RequiredPoseEntities;
    std::vector<world::EntityId> SocketHosts;
    u32 StagesRun = 0;
    StepStats Step;

    [[nodiscard]] bool IsAdvancing() const noexcept {
        return DeltaSec > 0.0f;
    }
};

// The engine holds this as const, so a tick can't change a field that is not mutable. Mutable is only what any tick
// could make again from the content; a value the next tick needs goes in a component or in AnimationWorldState.
struct AnimationEngine::ImplState {
    mutable AnimationGraphLibrary Graphs;
    mutable std::unordered_map<RetargetPairKey, RetargetRigPairPtr, RetargetPairKeyHasher> RigPairs;
    mutable std::vector<std::shared_ptr<ResolvedGraphClips>> GraphClips;
    mutable std::set<std::string> ReportedNames;
    mutable TickWork Tick;

    [[nodiscard]] static const asset::HumanoidAvatarPtr& ResolveSourceAvatar(
        asset::AssetManager& Assets,
        ClipLeaseSlot& Slot,
        const std::string& AvatarPath
    ) {
        if (Slot.SourceAvatar == nullptr || Slot.SourceAvatarPath != AvatarPath ||
            Slot.SourceAvatar->HasUnresolvedJoint()) {
            Slot.SourceAvatarPath = AvatarPath;
            Slot.SourceAvatar = Assets.FindOrLoadAvatar(AvatarPath);
        }
        return Slot.SourceAvatar;
    }

    [[nodiscard]] RetargetRigPairPtr GetOrBuildRigPair(
        const RetargetPairKey& Key,
        const asset::SkeletonAssetData& SourceSkeleton,
        const asset::SkeletonAssetData& TargetSkeleton
    ) const {
        RetargetRigPairPtr& Pair = RigPairs[Key];
        if (Pair == nullptr) {
            Pair = std::make_shared<const RetargetRigPair>(
                BuildRetargetRigPair(&SourceSkeleton, *Key.SourceAvatar, TargetSkeleton, *Key.TargetAvatar)
            );
        }
        return Pair;
    }

    // Without a clip while the clip or the skeleton it was made for is still loading, and when one of them failed to
    // load.
    ResolvedClipRef ResolveClipWithRetarget(
        asset::AssetManager& Assets,
        ClipLeaseSlot& Slot,
        std::string_view LogicalPath,
        const asset::SkeletonAssetData& TargetSkeleton,
        const asset::HumanoidAvatarPtr& TargetAvatar,
        bool WaitIfLoading
    ) const {
        ResolvedClipRef Out{};
        if (LogicalPath.empty()) {
            Slot = ClipLeaseSlot{};
            return Out;
        }

        const asset::AssetLoadState ClipState =
            Slot.Lease.HoldsSlot() ? Assets.GetState(Slot.Lease.Get()) : asset::AssetLoadState::Unloaded;
        if (Slot.Path != LogicalPath || ClipState == asset::AssetLoadState::Unloaded) {
            Slot.Path = std::string(LogicalPath);
            Slot.Lease = WaitIfLoading ? Assets.LoadAnimationSync(LogicalPath) : Assets.LoadAnimationAsync(LogicalPath);
            Slot.SourceAvatar.reset();
            Slot.RetargetFailureLogged = false;
        } else if (WaitIfLoading && ClipState == asset::AssetLoadState::Loading) {
            Assets.Wait(Slot.Lease.Get());
        }
        if (!Slot.Lease.HoldsSlot()) {
            return Out;
        }
        Out.Clip = Assets.GetAnimation(Slot.Lease.Get());
        Out.LoadFailed = Assets.GetState(Slot.Lease.Get()) == asset::AssetLoadState::Failed;
        if (!Out.Clip || Out.Clip->SourceAvatarPath.empty()) {
            return Out;
        }

        const std::string& AvatarPath = Out.Clip->SourceAvatarPath;
        const asset::HumanoidAvatarPtr& SourceAvatar = ResolveSourceAvatar(Assets, Slot, AvatarPath);
        if (SourceAvatar && SourceAvatar->SkeletonLogicalPath == TargetSkeleton.LogicalPath) {
            return Out;
        }
        if (!SourceAvatar || SourceAvatar->SkeletonLogicalPath.empty() || TargetAvatar == nullptr) {
            // Its joint numbers mean other joints here, so it cannot play as it is.
            if (!std::exchange(Slot.RetargetFailureLogged, true)) {
                PLANA_LOG_ERROR(
                    "Clip '{}' does not play on skeleton '{}': it was made for avatar '{}', and {}",
                    LogicalPath,
                    TargetSkeleton.LogicalPath,
                    AvatarPath,
                    TargetAvatar == nullptr ? "this skeleton has no avatar" : "that avatar names no skeleton that loads"
                );
            }
            return ResolvedClipRef{.LoadFailed = true};
        }
        Out.SourceSkeleton = LoadSkeleton(
            Assets,
            Slot.SourceSkeletonLease,
            Slot.SourceSkeletonPath,
            SourceAvatar->SkeletonLogicalPath,
            WaitIfLoading
        );
        if (!Out.SourceSkeleton) {
            const asset::AssetLoadState SkeletonState = Assets.GetState(Slot.SourceSkeletonLease.Get());
            return ResolvedClipRef{.LoadFailed = SkeletonState == asset::AssetLoadState::Failed};
        }
        // The avatar finds its joints once its skeleton is loaded.
        const RetargetPairKey PairKey{
            .SourceSkeletonHash = Out.SourceSkeleton->ContentHash,
            .TargetSkeletonHash = TargetSkeleton.ContentHash,
            .SourceAvatar = ResolveSourceAvatar(Assets, Slot, AvatarPath),
            .TargetAvatar = TargetAvatar,
        };
        if (Slot.RigPair == nullptr || Slot.RigPairKey != PairKey) {
            Slot.RigPair = GetOrBuildRigPair(PairKey, *Out.SourceSkeleton, TargetSkeleton);
            Slot.RigPairKey = PairKey;
        }
        Out.RigPair = Slot.RigPair;
        return Out;
    }

    // Resolves the clips of every state, not only those in use, so that they are loaded before the state is first
    // entered.
    void ResolveGraphClips(
        asset::AssetManager& Assets,
        ResolvedGraphClips& Clips,
        const CachedHumanoidJoints& Joints,
        bool WaitIfLoading
    ) const {
        const AnimationGraph& Graph = *Clips.Graph;
        const auto Resolve = [&](const std::string& ClipPath) {
            return ClipPath.empty() ? ResolvedClipRef{}
                                    : ResolveClipWithRetarget(
                                          Assets,
                                          Clips.Leases[ClipPath],
                                          ClipPath,
                                          *Clips.Skeleton,
                                          Clips.Avatar,
                                          WaitIfLoading
                                      );
        };
        const auto ResolveAll = [&](const std::vector<core::AnimationClipPath>& ClipPaths) {
            std::vector<ResolvedClipRef> Refs;
            std::ranges::transform(ClipPaths, std::back_inserter(Refs), Resolve, &core::AnimationClipPath::GetPath);
            return Refs;
        };
        Clips.LocomotionSamples.clear();
        for (const BlendSpaceSample2D& Sample : Graph.LocomotionSamples2D) {
            Clips.LocomotionSamples.push_back(
                EvaluateSampleInput{
                    .Ref = Resolve(Sample.ClipPath.GetPath()),
                    .VelocityLocal = Sample.VelocityLocal,
                    .PlaybackScale = Sample.PlaybackScale,
                }
            );
        }
        for (const auto& [StateKey, StateClip] : Graph.StateClips) {
            Clips.StateClips[StateKey] = ResolvedStateClips{
                .Settings = &StateClip,
                .Clip = Resolve(StateClip.ClipPath.GetPath()),
                .AirClip = Resolve(StateClip.AirClipPath.GetPath()),
                .LandClip = Resolve(StateClip.LandClipPath.GetPath()),
                .MovingClips = ResolveAll(StateClip.MovingClips),
                .MovingAirClips = ResolveAll(StateClip.MovingAirClips),
                .MovingLandClips = ResolveAll(StateClip.MovingLandClips),
            };
        }
        for (const auto& [Action, Layer] : Graph.UpperBodyLayers) {
            Clips.UpperBodyClips[Action] =
                ResolvedUpperBodyClip{.Settings = &Layer, .Clip = Resolve(Layer.ClipPath.GetPath())};
        }
        const auto IsLoaded = [](const ResolvedClipRef& Ref) {
            return Ref.Clip != nullptr;
        };
        Clips.TurnAroundClips.clear();
        for (const std::vector<std::string>* Paths : {&Graph.TurnAround.Clips, &Graph.TurnAround.RunClips}) {
            std::ranges::transform(*Paths, std::back_inserter(Clips.TurnAroundClips), Resolve);
        }
        if (!std::ranges::all_of(Clips.TurnAroundClips, IsLoaded)) {
            Clips.TurnAroundClips.clear();
        }
        Clips.MotionClips.clear();
        std::ranges::transform(Graph.MotionMatching.Clips, std::back_inserter(Clips.MotionClips), Resolve);
        const bool HasFeet = Joints.Hips >= 0 && Joints.LeftFoot >= 0 && Joints.RightFoot >= 0;
        if (Clips.Motion == nullptr && Graph.MotionMatching.IsEnabled() && HasFeet &&
            std::ranges::all_of(Clips.MotionClips, IsLoaded)) {
            Clips.Motion = BuildGraphMotionDatabase(Clips, Joints);
        }
    }

    [[nodiscard]] static std::shared_ptr<const MotionDatabase> BuildGraphMotionDatabase(
        const ResolvedGraphClips& Clips,
        const CachedHumanoidJoints& Joints
    ) {
        const MotionMatchingDescription& Settings = Clips.Graph->MotionMatching;
        std::vector<f32> Durations;
        Durations.reserve(Clips.MotionClips.size());
        for (const ResolvedClipRef& Ref : Clips.MotionClips) {
            Durations.push_back(Ref.Clip->DurationSec);
        }
        AnimationWorkerScratch BuildScratch;
        const MotionClipSampler Sampler = [&](u32 ClipIndex, f32 TimeSec, std::vector<JointLocalTransform>& OutPose) {
            SampleResolvedClip(
                *Clips.Skeleton,
                Clips.MotionClips[ClipIndex],
                TimeSec,
                false,
                OutPose,
                BuildScratch,
                nullptr
            );
        };
        auto Built = std::make_shared<const MotionDatabase>(BuildMotionDatabase(
            *Clips.Skeleton,
            MotionFeatureJoints{
                .Hips = Joints.Hips,
                .LeftFoot = Joints.LeftFoot,
                .RightFoot = Joints.RightFoot,
            },
            Settings.Clips,
            Durations,
            Settings.Variants,
            Sampler,
            Settings.Weights,
            Settings.Phases
        ));
        PLANA_LOG_INFO(
            "Motion matching database for skeleton '{}': {} frames from {} clips x {} variants",
            Clips.Skeleton->LogicalPath,
            Built->Frames.size(),
            Settings.Clips.size(),
            std::max<usize>(1, Settings.Variants.size())
        );
        return Built;
    }

    void StartGraphClips() const {
        std::erase_if(GraphClips, [](const std::shared_ptr<ResolvedGraphClips>& Clips) {
            return Clips.use_count() == 1;
        });
        for (const std::shared_ptr<ResolvedGraphClips>& Clips : GraphClips) {
            Clips->ResolvedThisTick = false;
        }
    }

    [[nodiscard]] const ResolvedGraphClips& FindOrResolveGraphClips(
        asset::AssetManager& Assets,
        AnimationCacheRuntimeComponent& State,
        const std::shared_ptr<const AnimationGraph>& Graph,
        bool WaitIfLoading
    ) const {
        const auto Shared = std::ranges::find_if(GraphClips, [&](const std::shared_ptr<ResolvedGraphClips>& Clips) {
            return Clips->Graph == Graph && Clips->Skeleton == State.Skeleton && Clips->Avatar == State.Avatar;
        });
        State.GraphClips = Shared != GraphClips.end() ? *Shared
                                                      : GraphClips.emplace_back(
                                                            std::make_shared<ResolvedGraphClips>(ResolvedGraphClips{
                                                                .Graph = Graph,
                                                                .Skeleton = State.Skeleton,
                                                                .Avatar = State.Avatar,
                                                            })
                                                        );
        ResolvedGraphClips& Clips = *State.GraphClips;
        if (!Clips.ResolvedThisTick) {
            Clips.ResolvedThisTick = true;
            ResolveGraphClips(Assets, Clips, State.Joints, WaitIfLoading);
        }
        return Clips;
    }

    void CollectRequiredPoseEntities(AnimationPrepareWorld TargetWorld) const {
        Tick.RequiredPoseEntities.clear();
        Tick.SocketHosts.clear();
        TargetWorld.Each<LeaderPoseComponent>([&](world::EntityId Entity, const LeaderPoseComponent& Follower) {
            if (!world::IsShown(TargetWorld, Entity) || !Follower.Leader.IsSet()) {
                return;
            }
            const world::EntityId LeaderEntity = TargetWorld.Resolve(Follower.Leader);
            if (LeaderEntity.IsValid() && LeaderEntity != Entity) {
                Tick.RequiredPoseEntities.push_back(LeaderEntity);
            }
        });
        TargetWorld.Each<world::BoneSocketComponent, world::ChildOfComponent>(
            [&](world::EntityId AttachEntity,
                const world::BoneSocketComponent& Socket,
                const world::ChildOfComponent& ChildOf) {
                if (Socket.SocketName.IsEmpty()) {
                    return;
                }
                const world::EntityId HostEntity = TargetWorld.Resolve(ChildOf.Parent);
                if (HostEntity.IsValid() && HostEntity != AttachEntity) {
                    Tick.RequiredPoseEntities.push_back(HostEntity);
                    Tick.SocketHosts.push_back(HostEntity);
                }
            }
        );
        std::ranges::sort(Tick.RequiredPoseEntities);
        std::ranges::sort(Tick.SocketHosts);
    }

    bool PrepareSpringRig(
        const SpringBoneComponent* SpringComponent,
        const asset::SkeletonAssetPtr& SkeletonPtr,
        AnimationCacheRuntimeComponent& State,
        SpringBoneRuntimeComponent* SpringRun
    ) const {
        const bool SpringActive = SpringComponent != nullptr && SpringRun != nullptr && SpringComponent->Enabled &&
            Tick.SpringTuning.Enabled && State.Avatar != nullptr && !State.Avatar->SpringBones.IsEmpty();
        if (SpringActive) {
            if (!State.SpringRig.RigBuilt || State.SpringRigAvatar != State.Avatar ||
                State.SpringRigSkeleton != SkeletonPtr ||
                State.SpringRigMaxJoints != Tick.SpringTuning.MaxJointsPerEntity) {
                BuildSpringBoneRig(
                    *SkeletonPtr,
                    State.Avatar->SpringBones,
                    Tick.SpringTuning.MaxJointsPerEntity,
                    State.SpringRig
                );
                State.SpringRigAvatar = State.Avatar;
                State.SpringRigSkeleton = SkeletonPtr;
                State.SpringRigMaxJoints = Tick.SpringTuning.MaxJointsPerEntity;
                if (State.SpringRig.JointsOverBudget > 0u) {
                    PLANA_LOG_WARN(
                        "SpringBone budget of {} joints per entity leaves {} swinging joints unsimulated; raise "
                        "max_joints_per_entity of the spring_bone tuning",
                        Tick.SpringTuning.MaxJointsPerEntity,
                        State.SpringRig.JointsOverBudget
                    );
                }
            }
            ++Tick.Step.SpringEntities;
            PrepareSpringBoneSimulation(State.SpringRig, SpringRun->Simulation);
            Tick.Step.SpringJoints += static_cast<u32>(State.SpringRig.SimJoints.size());
            Tick.Step.SpringJointsOverBudget += State.SpringRig.JointsOverBudget;
        } else if (SpringRun != nullptr && SpringRun->Simulation.SimInitialized) {
            ResetSpringBoneSimulation(SpringRun->Simulation);
        }
        return SpringActive;
    }

    [[nodiscard]] bool LooksSmall(const world::TransformComponent& Transform, f32 SkeletonSizeM) const {
        // 40 pixels of a 1080-pixel view: a running pose held for one tick is then about 2 pixels off.
        constexpr f32 SmallViewFraction = 40.0f / 1080.0f;
        if (!Tick.Viewer) {
            return false;
        }
        const f32 DistanceM = static_cast<f32>(std::sqrt(Transform.Position.DistanceSquaredTo(Tick.Viewer->Position)));
        const f32 ViewHeightM = Tick.Viewer->ViewHeightM + (DistanceM * Tick.Viewer->ViewHeightPerM);
        const core::Vec3 Scale = glm::abs(Transform.Scale);
        return SkeletonSizeM * std::max({Scale.x, Scale.y, Scale.z}) <= SmallViewFraction * ViewHeightM;
    }

    // Only a pose that is just looked at may wait: root motion, actions and what hangs on a bone feed the game.
    [[nodiscard]] bool CanThrottle(
        world::EntityId Entity,
        const AnimatorRuntimeComponent& Run,
        const SkinnedMeshRuntimeComponent& MeshRun,
        const AnimatorComponent* Animator,
        const AnimationGraph* Graph
    ) const {
        if (MeshRun.ModelSpaceMatrices.empty() || Run.RagdollDriven || !Run.UpperBodyActionName.IsEmpty() ||
            std::ranges::binary_search(Tick.SocketHosts, Entity)) {
            return false;
        }
        if (Animator == nullptr) {
            return true;
        }
        const AnimationStateClipDescription* StateClip = Graph != nullptr ? FindTargetStateClip(*Graph, Run) : nullptr;
        return !Animator->EnableRootMotion && (StateClip == nullptr || !StateClip->ExtractRootMotion) &&
            Run.TargetState != LocomotionAnimationState::CustomState &&
            Run.TargetState != LocomotionAnimationState::Ragdoll;
    }

    // The time to evaluate the entity with now, or nothing when this tick skips it. The time of a skipped tick is
    // added to the next evaluation.
    [[nodiscard]] std::optional<f32> TakeEvaluationTime(
        world::EntityId Entity,
        AnimatorRuntimeComponent& Run,
        bool Throttles,
        f32 DeltaSec
    ) const {
        if (DeltaSec <= 0.0f) {
            return DeltaSec;
        }
        Run.AccumulatedThrottleSec += DeltaSec;
        if (Throttles && (static_cast<u64>(Entity.Index) + Tick.State.StepsExecuted) % 2u != 0u) {
            return std::nullopt;
        }
        return std::exchange(Run.AccumulatedThrottleSec, 0.0f);
    }

    void ResolveAnimatorClips(
        asset::AssetManager& Assets,
        AnimationCacheRuntimeComponent& State,
        EvaluationWorkItem& Item,
        const asset::SkeletonAssetPtr& SkeletonPtr,
        const AnimatorRuntimeComponent& Run,
        bool WaitForAssets
    ) const {
        const ResolvedGraphClips* const Clips =
            Item.Graph != nullptr ? &FindOrResolveGraphClips(Assets, State, Item.Graph, WaitForAssets) : nullptr;
        if (Item.ClipPlayer != nullptr) {
            Item.PlayerClip = ResolveClipWithRetarget(
                Assets,
                State.PlayerClipLease,
                Item.ClipPlayer->ClipAssetPath.GetPath(),
                *SkeletonPtr,
                State.Avatar,
                WaitForAssets
            );
        } else if (Clips != nullptr) {
            Item.GraphSamples2D = Clips->LocomotionSamples;
            Item.TurnAroundClips = Clips->TurnAroundClips;
            if (Item.Graph->MotionMatching.IsEnabled()) {
                Item.MotionSettings = &Item.Graph->MotionMatching;
                Item.MotionClips = Clips->MotionClips;
                Item.MotionDatabasePtr = Clips->Motion;
            }
            UseStateClips(Item, *Clips, Run);
            if (Run.TargetState == LocomotionAnimationState::CustomState &&
                FindTargetStateClip(*Item.Graph, Run) == nullptr && Item.GraphPlayer->OverrideClipPath.IsSet()) {
                static const AnimationStateClipDescription LoopingOverride{.Looping = true};
                Item.StateSettings = &LoopingOverride;
                Item.ActiveStateClip = ResolveClipWithRetarget(
                    Assets,
                    State.OverrideClipLease,
                    Item.GraphPlayer->OverrideClipPath.GetPath(),
                    *SkeletonPtr,
                    State.Avatar,
                    WaitForAssets
                );
            }
        }

        if (Run.TargetUpperBodyAction.IsEmpty() || Run.TargetUpperBodyWeight <= 1e-3f) {
            return;
        }
        if (Clips != nullptr) {
            const auto Layer = Clips->UpperBodyClips.find(Run.TargetUpperBodyAction);
            if (Layer != Clips->UpperBodyClips.end()) {
                Item.UpperLayerSettings = Layer->second.Settings;
                Item.UpperLayerClip = Layer->second.Clip;
                if (Layer->second.Settings->ClipPath.IsSet()) {
                    return;
                }
            }
        }
        if (IsClipPath(Run.TargetUpperBodyAction)) {
            Item.UpperLayerClip = ResolveClipWithRetarget(
                Assets,
                State.UpperBodyClipLease,
                Run.TargetUpperBodyAction.GetText(),
                *SkeletonPtr,
                State.Avatar,
                WaitForAssets
            );
        }
    }

    static void StartAnimatorClocks(AnimationPrepareWorld TargetWorld) {
        TargetWorld.Each<AnimatorRuntimeComponent>([&](world::EntityId Entity, AnimatorRuntimeComponent& Carried) {
            if (!Carried.ClockStarted) {
                const AnimatorComponent* Animator = TargetWorld.TryGet<AnimatorComponent>(Entity);
                Carried.CurrentTimeSec = Animator != nullptr ? Animator->StartTimeSec : 0.0f;
                Carried.ClockStarted = true;
            }
        });
    }

    void PrepareEntity(
        AnimationPrepareWorld TargetWorld,
        asset::AssetManager& Assets,
        world::EntityId Entity,
        const SkinnedMeshComponent& SkeletonMesh,
        TickRequests& Requests,
        bool WaitForAssets
    ) const {
        auto* const Cache = TargetWorld.TryGet<AnimationCacheRuntimeComponent>(Entity);
        auto* const Run = TargetWorld.TryGet<AnimatorRuntimeComponent>(Entity);
        if (Cache == nullptr || Run == nullptr) {
            return;
        }
        AnimationCacheRuntimeComponent& State = *Cache;
        EvaluationWorkItem Item{};
        Item.Entity = Entity;
        Item.State = &State;
        Item.Carried = Run;
        Item.MeshRun = &TargetWorld.Get<SkinnedMeshRuntimeComponent>(Entity);
        Item.SkeletonMesh = &SkeletonMesh;
        Item.Animator = TargetWorld.TryGet<AnimatorComponent>(Entity);
        if (Item.Animator != nullptr) {
            Item.ClipPlayer = TargetWorld.TryGet<AnimationClipPlayerComponent>(Entity);
            Item.GraphPlayer = TargetWorld.TryGet<AnimationGraphPlayerComponent>(Entity);
        }
        if (Item.GraphPlayer != nullptr) {
            Item.Graph = Graphs.GetOrLoad(Item.GraphPlayer->Graph.GetPath());
        }
        WarnUnknownGraphNames(Item.Animator, Item.GraphPlayer, Item.Graph.get(), ReportedNames);
        auto* const SpringRun = TargetWorld.TryGet<SpringBoneRuntimeComponent>(Entity);
        Item.ExternalDrive = ApplyTickRequests(
            Requests,
            Entity,
            Item.Animator,
            Item.GraphPlayer,
            Item.Graph.get(),
            LocomotionInputOr(TargetWorld.TryGet<LocomotionInputRuntimeComponent>(Entity)).Posture,
            Tick.IsAdvancing(),
            *Run,
            SpringRun
        );

        State.Leader = TargetWorld.MakeRef(FindPoseLeader(TargetWorld, Assets, Entity, SkeletonMesh));
        if (State.Leader.IsSet()) {
            *Item.MeshRun = SkinnedMeshRuntimeComponent{.ShowsLeaderPose = true};
            return;
        }
        Item.MeshRun->ShowsLeaderPose = false;
        if (!world::IsShown(TargetWorld, Entity) && !std::ranges::binary_search(Tick.RequiredPoseEntities, Entity)) {
            return;
        }
        if (!BindSkeletonAndAvatar(Assets, SkeletonMesh, State, WaitForAssets)) {
            return;
        }
        Item.Skeleton = State.Skeleton;
        Item.MeshRun->Avatar = State.Avatar;

        if (Item.ExternalDrive) {
            FollowExternalDrive(Item);
        }
        const auto* const SpringComponent = TargetWorld.TryGet<SpringBoneComponent>(Entity);
        const bool SpringActive = PrepareSpringRig(SpringComponent, State.Skeleton, State, SpringRun);

        const auto* const Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
        const bool Throttles = Transform != nullptr && LooksSmall(*Transform, State.SkeletonSizeM) &&
            CanThrottle(Entity, *Run, *Item.MeshRun, Item.Animator, Item.Graph.get());
        const std::optional<f32> EvaluationSec = TakeEvaluationTime(Entity, *Run, Throttles, Tick.DeltaSec);
        if (!EvaluationSec) {
            ++Tick.Step.ThrottledEntities;
            return;
        }
        Item.EffectiveDeltaSec = *EvaluationSec;
        BindPoseSettings(TargetWorld, Item);
        if (Transform != nullptr) {
            Item.EntityWorldPosition = Transform->Position;
            Item.PositionOnGround = Transform->Position.Translated(-Item.Input->GroundTravelM);
            Item.EntityWorldRotation = Transform->Rotation;
            Item.EntityWorldScale = Transform->Scale;
            Item.EntityTeleportSerial = Transform->TeleportSerial;
        }
        if (SpringActive && !State.SpringRig.SimJoints.empty()) {
            Item.SpringComponent = SpringComponent;
            Item.SpringRun = SpringRun;
            Item.SpringTuning = &Tick.SpringTuning;
            Item.TickDeltaSec = Tick.DeltaSec;
            Item.SpringSimTimeSec = Tick.State.SimTimeSec;
        }
        if (Item.Animator != nullptr) {
            ResolveAnimatorClips(Assets, State, Item, State.Skeleton, *Run, WaitForAssets);
        }
        Tick.Items.push_back(std::move(Item));
    }

    // Returns false while the skeleton is not there to pose.
    [[nodiscard]] static bool BindSkeletonAndAvatar(
        asset::AssetManager& Assets,
        const SkinnedMeshComponent& SkeletonMesh,
        AnimationCacheRuntimeComponent& State,
        bool WaitForAssets
    ) {
        if (!SkeletonMesh.SkeletonAssetPath.IsSet()) {
            return false;
        }
        const std::string& SkeletonPath = SkeletonMesh.SkeletonAssetPath.GetPath();
        const asset::SkeletonAssetPtr Skeleton =
            LoadSkeleton(Assets, State.SkeletonLease, State.SkeletonPath, SkeletonPath, WaitForAssets);
        if (!Skeleton || Skeleton->Joints.empty()) {
            return false;
        }
        if (State.Skeleton != Skeleton) {
            State.Skeleton = Skeleton;
            State.SkeletonSizeM = MeasureSkeletonSize(*Skeleton);
            State.Avatar.reset();
        }
        const std::string& AvatarPath =
            SkeletonMesh.AvatarAssetPath.IsSet() ? SkeletonMesh.AvatarAssetPath.GetPath() : SkeletonPath;
        if (!State.Avatar || State.CachedAvatarPath != AvatarPath) {
            State.CachedAvatarPath = AvatarPath;
            State.Avatar = Assets.FindOrLoadAvatar(AvatarPath);
            State.Joints.Resolved = false;
        }
        if (!State.Joints.Resolved) {
            CacheHumanoidJointIndices(*Skeleton, State.Avatar.get(), State.Joints);
            State.RootYawBaseValid = false;
        }
        return true;
    }

    // Shows one clip at the time that the driver set, in place of the entity's own players.
    static void FollowExternalDrive(EvaluationWorkItem& Item) {
        AnimationCacheRuntimeComponent& State = *Item.State;
        State.DrivenAnimator = *Item.Animator;
        State.DrivenAnimator.Playing = false;
        State.DrivenClipPlayer =
            AnimationClipPlayerComponent{.ClipAssetPath = Item.Carried->ExternalClipPath, .Looping = false};
        Item.Carried->CurrentTimeSec = Item.Carried->ExternalTimeSec;
        Item.Animator = &State.DrivenAnimator;
        Item.ClipPlayer = &State.DrivenClipPlayer;
        Item.GraphPlayer = nullptr;
        Item.Graph = nullptr;
    }

    static void BindWorkItem(AnimationStageWorld TargetWorld, EvaluationWorkItem& Item) {
        if (Item.Gone) {
            return;
        }
        const world::EntityId Entity = Item.Entity;
        auto* const Mesh = TargetWorld.IsAlive(Entity) ? TargetWorld.TryGet<SkinnedMeshComponent>(Entity) : nullptr;
        auto* const Carried = Mesh != nullptr ? TargetWorld.TryGet<AnimatorRuntimeComponent>(Entity) : nullptr;
        auto* const MeshRun = Mesh != nullptr ? TargetWorld.TryGet<SkinnedMeshRuntimeComponent>(Entity) : nullptr;
        auto* const Cache = Mesh != nullptr ? TargetWorld.TryGet<AnimationCacheRuntimeComponent>(Entity) : nullptr;
        const AnimatorComponent* Animator = nullptr;
        const AnimationClipPlayerComponent* ClipPlayer = nullptr;
        const AnimationGraphPlayerComponent* GraphPlayer = nullptr;
        if (Carried != nullptr && Cache != nullptr && Item.Animator != nullptr) {
            if (Item.ExternalDrive) {
                Animator = &Cache->DrivenAnimator;
                ClipPlayer = &Cache->DrivenClipPlayer;
            } else {
                Animator = TargetWorld.TryGet<AnimatorComponent>(Entity);
                ClipPlayer = TargetWorld.TryGet<AnimationClipPlayerComponent>(Entity);
                GraphPlayer = TargetWorld.TryGet<AnimationGraphPlayerComponent>(Entity);
            }
        }
        const bool PlayerGone = (Item.ClipPlayer != nullptr && ClipPlayer == nullptr) ||
            (Item.GraphPlayer != nullptr && GraphPlayer == nullptr);
        if (Carried == nullptr || MeshRun == nullptr || Cache == nullptr ||
            (Item.Animator != nullptr && Animator == nullptr) || PlayerGone) {
            Item.Gone = true;
            Item.State = nullptr;
            Item.Carried = nullptr;
            Item.MeshRun = nullptr;
            return;
        }
        Item.State = Cache;
        Item.Carried = Carried;
        Item.MeshRun = MeshRun;
        Item.SkeletonMesh = Mesh;
        Item.Animator = Animator;
        Item.ClipPlayer = ClipPlayer;
        Item.GraphPlayer = GraphPlayer;
        BindPoseSettings(TargetWorld, Item);
        if (Item.SpringComponent != nullptr) {
            Item.SpringComponent = TargetWorld.TryGet<SpringBoneComponent>(Entity);
            Item.SpringRun = TargetWorld.TryGet<SpringBoneRuntimeComponent>(Entity);
            if (Item.SpringRun == nullptr) {
                Item.SpringComponent = nullptr;
            }
        }
    }
};

namespace {

// The cache of the entity whose pose this one shows: its leader's, or its own.
template <typename WorldType>
[[nodiscard]] const AnimationCacheRuntimeComponent* FindShownCache(
    const WorldType& TargetWorld,
    world::EntityId Entity
) {
    const auto* const Own = TargetWorld.template TryGet<AnimationCacheRuntimeComponent>(Entity);
    if (Own == nullptr || !Own->Leader.IsSet()) {
        return Own;
    }
    const auto* const Leader =
        TargetWorld.template TryGet<AnimationCacheRuntimeComponent>(TargetWorld.Resolve(Own->Leader));
    return Leader != nullptr ? Leader : Own;
}

}  // namespace

AnimationEngine::AnimationEngine()
    : Impl(std::make_unique<const ImplState>()) {}

AnimationEngine::~AnimationEngine() = default;

namespace {

[[nodiscard]] world::BoneSocketRuntimeComponent PlaceBoneSocket(
    const AnimationCacheRuntimeComponent* HostState,
    std::span<const core::Mat4> HostModelMatrices,
    asset::AssetManager& Assets,
    core::StringId SocketName,
    std::set<std::string>& ReportedNames
) {
    if (HostState == nullptr || HostModelMatrices.empty() || SocketName.IsEmpty()) {
        return {};
    }
    i32 JointIndex = -1;
    core::Mat4 SocketFromJoint{1.0f};
    core::Vec3 SocketScale{1.0f, 1.0f, 1.0f};
    if (HostState->Avatar != nullptr) {
        if (const asset::BoneSocketDescription* Description = HostState->Avatar->FindSocket(SocketName.GetText());
            Description != nullptr && Description->JointIndex >= 0) {
            JointIndex = Description->JointIndex;
            SocketFromJoint =
                glm::translate(core::Mat4{1.0f}, Description->LocalOffset) * glm::mat4_cast(Description->LocalRotation);
            SocketScale = Description->LocalScale;
        }
    }
    if (JointIndex < 0 && HostState->SkeletonLease.HoldsSlot()) {
        if (const asset::SkeletonAssetPtr HostSkeleton = Assets.GetSkeleton(HostState->SkeletonLease.Get())) {
            JointIndex = HostSkeleton->FindJointIndexByName(SocketName.GetText());
            if (JointIndex < 0 &&
                ReportedNames.insert(std::format("{} {}", HostSkeleton->LogicalPath, SocketName.GetText())).second) {
                PLANA_LOG_WARN(
                    "BoneSocket stays at its parent's origin: skeleton '{}' has no socket or joint '{}'",
                    HostSkeleton->LogicalPath,
                    SocketName.GetText()
                );
            }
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
    TargetWorld.RegisterComponent<LocomotionInputRuntimeComponent>();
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
    TargetWorld.RegisterComponent<AnimationCacheRuntimeComponent>();
    TargetWorld.SetResource(AnimationWorldState{});
    TargetWorld.RegisterTuning<SpringBoneTuningParams>();
    TargetWorld.RegisterRequest<AnimationActionRequest>();
    TargetWorld.RegisterRequest<AnimationUpperBodyActionRequest>();
    TargetWorld.RegisterRequest<AnimationExternalDriveRequest>();
    TargetWorld.RegisterRequest<AnimationRagdollPoseRequest>();
    TargetWorld.RegisterMessage<AnimationNotifyMessage>();
}

void AnimationEngine::DropSharedCaches() {
    Impl->RigPairs.clear();
    Impl->GraphClips.clear();
    Impl->Tick = {};
}

AnimationGraphLibrary& AnimationEngine::GetAnimationGraphs() noexcept {
    return Impl->Graphs;
}

const AnimationGraphLibrary& AnimationEngine::GetAnimationGraphs() const noexcept {
    return Impl->Graphs;
}

void AnimationEngine::RunStage(AnimationStage Stage, AnimationStageWorld TargetWorld, core::JobSystem& Jobs) const {
    PLANA_ASSERT(
        Stage != AnimationStage::Prepare && Stage != AnimationStage::Finish,
        "anim.prepare and anim.finish run through AnimationEngine::Prepare and Finish"
    );
    core::Timer StageTimer;
    if (CanRunItems(Stage)) {
        RunItems(Stage, TargetWorld, Jobs);
    }
    Impl->Tick.Step.DurationMs += StageTimer.ElapsedMs();
}

bool AnimationEngine::CanRunItems(AnimationStage Stage) const {
    const bool AfterPose = Stage == AnimationStage::SpringBone || Stage == AnimationStage::Finish;
    const AnimationStage Needed = AfterPose ? AnimationStage::Pose : PreviousStage(Stage);
    return (Impl->Tick.StagesRun & StageBit(Needed)) != 0u;
}

void AnimationEngine::RunItems(AnimationStage Stage, AnimationStageWorld TargetWorld, core::JobSystem& Jobs) const {
    PLANA_PROFILE_SCOPE("AnimationEngine::RunStage");
    for (EvaluationWorkItem& Item : Impl->Tick.Items) {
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
        case AnimationStage::SpringBone:
            PerItem = &RunSpringBoneStage;
            break;
        case AnimationStage::Finish:
            PerItem = &RunFinishStage;
            break;
    }
    const auto RunRange = [&](u32 Begin, u32 End) {
        for (u32 Index = Begin; Index < End; ++Index) {
            if (!Impl->Tick.Items[Index].Gone) {
                PerItem(Impl->Tick.Items[Index]);
            }
        }
    };
    const auto ItemCount = static_cast<u32>(Impl->Tick.Items.size());
    if (ItemCount >= 2u && Jobs.IsInitialized()) {
        // Enough jobs to even out characters of different cost; a job each would cost a crowd more than it evens out.
        constexpr u32 JobsPerThread = 8;
        const u32 JobCount = (Jobs.GetWorkerCount() + 1u) * JobsPerThread;
        Jobs.Wait(Jobs.ParallelFor(ItemCount, ((ItemCount - 1u) / JobCount) + 1u, RunRange));
    } else {
        RunRange(0u, ItemCount);
    }
    Impl->Tick.StagesRun |= StageBit(Stage);
}

void AnimationEngine::Prepare(
    AnimationPrepareWorld TargetWorld,
    asset::AssetManager& Assets,
    const AnimationPrepareOptions& Options
) const {
    PLANA_PROFILE_SCOPE("AnimationEngine::Prepare");
    core::Timer StepTimer;
    AnimationWorldState& State = TargetWorld.GetResource<AnimationWorldState>();
    if (const u64 Revision = Assets.GetManifestRevision(); Revision != State.AssetManifestRevision) {
        Impl->RigPairs.clear();
        Impl->GraphClips.clear();
        ForgetEntityCaches(TargetWorld);
        State.AssetManifestRevision = Revision;
    }
    std::vector<EvaluationWorkItem> Items = std::move(Impl->Tick.Items);
    Items.clear();
    Impl->Tick = TickWork{
        .DeltaSec = Options.DeltaSec,
        .Viewer = Options.Viewer,
        .SpringTuning = TargetWorld.GetResource<SpringBoneTuningParams>(),
        .SpringTuningRevision = TargetWorld.GetTuningRevision<SpringBoneTuningParams>(),
        .Items = std::move(Items),
        .StagesRun = StageBit(AnimationStage::Prepare),
    };
    AddWeatherWind(Impl->Tick.SpringTuning.Wind, Options.WeatherWindMps);
    const bool Advancing = Impl->Tick.IsAdvancing();
    if (Advancing) {
        State.SimTimeSec += static_cast<f64>(Options.DeltaSec);
    }
    Impl->Tick.State = State;
    Impl->CollectRequiredPoseEntities(TargetWorld);
    Impl->StartAnimatorClocks(TargetWorld);
    Impl->StartGraphClips();

    TickRequests Requests = TakeTickRequests(TargetWorld);
    TargetWorld.Each<SkinnedMeshComponent>([&](world::EntityId Entity, const SkinnedMeshComponent& SkeletonMesh) {
        Impl->PrepareEntity(TargetWorld, Assets, Entity, SkeletonMesh, Requests, Options.WaitForAssets);
    });
    if (Advancing) {
        ++State.StepsExecuted;
    }
    Impl->Tick.Step.DurationMs = StepTimer.ElapsedMs();
}

void AnimationEngine::ForgetEntityCaches(AnimationCacheWorld TargetWorld) {
    TargetWorld.Each<AnimationCacheRuntimeComponent>([](world::EntityId, AnimationCacheRuntimeComponent& Cache) {
        Cache = {};
    });
}

void AnimationEngine::Finish(
    AnimationFinishWorld TargetWorld,
    asset::AssetManager& Assets,
    core::JobSystem& Jobs
) const {
    core::Timer StageTimer;
    const bool Evaluated = CanRunItems(AnimationStage::Finish);
    if (Evaluated) {
        RunItems(AnimationStage::Finish, TargetWorld, Jobs);
    }
    for (const EvaluationWorkItem& Item : Impl->Tick.Items) {
        if (Item.Gone || !Evaluated) {
            continue;
        }
        Impl->Tick.Step.EvaluatedJoints += static_cast<u32>(Item.MeshRun->SkinningMatrices.size());
        for (AnimationNotifyMessage Notify : Item.State->LocalNotifies) {
            Notify.Source = TargetWorld.MakeRef(Item.Entity);
            TargetWorld.WriteMessage(Notify);
        }
    }

    TargetWorld.Each<world::BoneSocketComponent, world::ChildOfComponent>([&](world::EntityId AttachEntity,
                                                                              const world::BoneSocketComponent& Socket,
                                                                              const world::ChildOfComponent& ChildOf) {
        if (!TargetWorld.Has<world::BoneSocketRuntimeComponent>(AttachEntity)) {
            return;
        }
        const world::EntityId HostEntity = TargetWorld.Resolve(ChildOf.Parent);
        const world::BoneSocketRuntimeComponent Placed = HostEntity.IsValid() && HostEntity != AttachEntity
            ? PlaceBoneSocket(
                  FindShownCache(TargetWorld, HostEntity),
                  FindModelSpaceMatrices(TargetWorld, HostEntity),
                  Assets,
                  Socket.SocketName,
                  Impl->ReportedNames
              )
            : world::BoneSocketRuntimeComponent{};
        TargetWorld.Set(AttachEntity, Placed);
    });

    Impl->Tick.Step.EvaluatedEntities = Evaluated ? static_cast<u32>(Impl->Tick.Items.size()) : 0u;
    Impl->Tick.Step.DurationMs += StageTimer.ElapsedMs();
}

namespace {

// Per joint, the model matrix of the limb that moves it.
std::vector<std::optional<core::Mat4>> LimbModelMatrices(
    const asset::SkeletonAssetData& Skeleton,
    const world::TransformComponent& Transform,
    std::span<const RagdollLimbWorldPose> LimbPoses
) {
    const auto InverseOf = [](f32 Scale) {
        return std::abs(Scale) > 1e-4f ? 1.0f / Scale : 1.0f;
    };
    const core::Quat ToModelRotation = glm::inverse(Transform.Rotation);
    const core::Vec3 ToModelScale{
        InverseOf(Transform.Scale.x),
        InverseOf(Transform.Scale.y),
        InverseOf(Transform.Scale.z)
    };
    std::vector<std::optional<core::Mat4>> Matrices(Skeleton.Joints.size());
    for (const RagdollLimbWorldPose& Limb : LimbPoses) {
        if (!IsValidJointIndex(Limb.JointIndex, Matrices.size())) {
            continue;
        }
        const auto Joint = static_cast<usize>(Limb.JointIndex);
        const core::Vec3 FromEntity{Limb.WorldPosition.OffsetFrom(Transform.Position)};
        const core::Vec3 Position = (ToModelRotation * FromEntity) * ToModelScale;
        const core::Quat Rotation = glm::normalize(ToModelRotation * Limb.WorldRotation);
        Matrices[Joint] = core::ComposeTransform(Position, Rotation, Skeleton.Joints[Joint].BindScale);
    }
    return Matrices;
}

// A joint without a limb keeps its local pose under its parent.
void PoseFromLimbs(
    const asset::SkeletonAssetData& Skeleton,
    std::span<const std::optional<core::Mat4>> LimbModels,
    SkinnedMeshRuntimeComponent& MeshRun
) {
    const usize JointCount = Skeleton.Joints.size();
    MeshRun.ModelSpaceMatrices.resize(JointCount, core::Mat4{1.0f});
    MeshRun.SkinningMatrices.resize(JointCount, core::Mat4{1.0f});
    for (usize Joint = 0; Joint < JointCount; ++Joint) {
        const i32 Parent = Skeleton.Joints[Joint].ParentIndex;
        const core::Mat4 ParentModel =
            Parent >= 0 ? MeshRun.ModelSpaceMatrices[static_cast<usize>(Parent)] : core::Mat4{1.0f};
        JointLocalTransform& Local = MeshRun.LocalPoses[Joint];
        core::Mat4& Model = MeshRun.ModelSpaceMatrices[Joint];
        if (const std::optional<core::Mat4>& LimbModel = LimbModels[Joint]; LimbModel.has_value()) {
            Model = *LimbModel;
            const core::Mat4 LocalMatrix = glm::inverse(ParentModel) * Model;
            Local.Translation = core::Vec3{LocalMatrix[3]};
            Local.Rotation = core::ExtractRotation(LocalMatrix);
        } else {
            Model = ParentModel * Local.ToMatrix();
        }
        MeshRun.SkinningMatrices[Joint] = Model * Skeleton.Joints[Joint].InverseBindMatrix;
    }
}

}  // namespace

void AnimationEngine::ApplyRagdollWorldPoses(
    AnimationRagdollPoseWorld TargetWorld,
    asset::AssetManager& Assets,
    world::EntityId Entity,
    std::span<const RagdollLimbWorldPose> LimbPoses,
    bool WaitForAssets
) const {
    if (LimbPoses.empty()) {
        return;
    }
    const auto* SkeletonMesh = TargetWorld.TryGet<SkinnedMeshComponent>(Entity);
    const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
    if (SkeletonMesh == nullptr || Transform == nullptr || !SkeletonMesh->SkeletonAssetPath.IsSet()) {
        return;
    }

    auto* const Cache = TargetWorld.TryGet<AnimationCacheRuntimeComponent>(Entity);
    auto* const RunPtr = TargetWorld.TryGet<AnimatorRuntimeComponent>(Entity);
    auto* const MeshRunPtr = TargetWorld.TryGet<SkinnedMeshRuntimeComponent>(Entity);
    if (Cache == nullptr || RunPtr == nullptr || MeshRunPtr == nullptr) {
        return;
    }
    AnimatorRuntimeComponent& Run = *RunPtr;
    SkinnedMeshRuntimeComponent& MeshRun = *MeshRunPtr;
    const asset::SkeletonAssetPtr SkeletonPtr = LoadSkeleton(
        Assets,
        Cache->SkeletonLease,
        Cache->SkeletonPath,
        SkeletonMesh->SkeletonAssetPath.GetPath(),
        WaitForAssets
    );
    if (!SkeletonPtr || SkeletonPtr->Joints.empty()) {
        return;
    }

    if (MeshRun.LocalPoses.size() != SkeletonPtr->Joints.size()) {
        InitializeBindPose(*SkeletonPtr, MeshRun.LocalPoses);
    }
    Run.PreviousLocalPoses = MeshRun.LocalPoses;
    PoseFromLimbs(*SkeletonPtr, LimbModelMatrices(*SkeletonPtr, *Transform, LimbPoses), MeshRun);

    Run.RagdollDriven = true;
    Run.BasePoses.clear();
    ResetGroundedMotion(Run);
    Run.ActiveState = LocomotionAnimationState::Ragdoll;
    Run.StateInitialized = true;
    Run.TargetState = LocomotionAnimationState::Ragdoll;
    Run.TargetCustomStateName = {};
    Run.ActionStateName = {};
}

core::Json AnimationEngine::Inspect(const world::World& TargetWorld) const {
    const AnimationWorldState& State = *TargetWorld.TryGetResource<AnimationWorldState>();
    const StepStats& Step = Impl->Tick.Step;
    usize TrackedEntities = 0;
    TargetWorld.Each<AnimationCacheRuntimeComponent>([&](world::EntityId, const AnimationCacheRuntimeComponent&) {
        ++TrackedEntities;
    });
    return core::Json{
        {"subsystem", "plana::anim::AnimationEngine"},
        {"steps_executed", State.StepsExecuted},
        {"tracked_entities", TrackedEntities},
        {"cached_retarget_pairs", Impl->RigPairs.size()},
        {"last_evaluated_entities", Step.EvaluatedEntities},
        {"last_throttled_entities", Step.ThrottledEntities},
        {"last_evaluated_joints", Step.EvaluatedJoints},
        {"last_step_ms", Step.DurationMs},
        {"animation_graphs", Impl->Graphs.Inspect()},
        {"spring_bones",
         {
             {"enabled", Impl->Tick.SpringTuning.Enabled},
             {"tuning_revision", Impl->Tick.SpringTuningRevision},
             {"last_simulated_entities", Step.SpringEntities},
             {"last_simulated_joints", Step.SpringJoints},
             {"last_joints_over_budget", Step.SpringJointsOverBudget},
             {"sim_time_sec", State.SimTimeSec},
         }},
    };
}

namespace {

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
        {"clip_choice", Breakdown.ClipChoice},
    };
}

core::Json MotionMatchingToJson(const AnimatorRuntimeComponent& Run, const MotionDatabase* Database) {
    const MotionMatchingState& Motion = Run.MotionMatching;
    return {
        {"database_frames", Database != nullptr ? Database->Frames.size() : 0u},
        {"active", Motion.Active},
        {"clip_index", Motion.ClipIndex},
        {"clip_time_sec", Motion.ClipTimeSec},
        {"last_cost", Motion.LastCost},
        {"jump_count", Motion.JumpCount},
        {"steady_gait_blend", Motion.SteadyGaitBlend},
        {"steady_gait_sec", Motion.SteadyGaitSec},
        {"source_switch_count", Motion.SourceSwitchCount},
        {"yaw_rate_rad_per_sec", Run.Trajectory.YawRateRadPerSec},
        {"trajectory", TrajectoryToJson(Run.Trajectory.Path)},
        {"last_query", TrajectoryToJson(Motion.LastQuery)},
        {"last_search",
         {
             {"current", MotionCostBreakdownToJson(Motion.CurrentBreakdown)},
             {"best", MotionCostBreakdownToJson(Motion.BestBreakdown)},
         }},
    };
}

core::Json BlendSpaceToJson(const AnimationCacheRuntimeComponent& State) {
    core::Json BlendArray = core::Json::MakeArray();
    if (!State.GraphClips) {
        return BlendArray;
    }
    const std::vector<BlendSpaceSample2D>& Samples = State.GraphClips->Graph->LocomotionSamples2D;
    const usize BlendCount = std::min(State.LastBlendWeights2D.size(), Samples.size());
    for (usize Index = 0; Index < BlendCount; ++Index) {
        BlendArray.PushBack({
            {"clip", Samples[Index].ClipPath.GetPath()},
            {"weight", State.LastBlendWeights2D[Index]},
        });
    }
    return BlendArray;
}

core::Json AvatarToJson(const asset::HumanoidAvatarData& Avatar, std::span<const core::Mat4> ModelMatrices) {
    core::Json MappedBones = core::Json::MakeObject();
    for (usize BIndex = 0; BIndex < Avatar.Bones.size(); ++BIndex) {
        const asset::HumanoidBoneMapping& Mapping = Avatar.Bones[BIndex];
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
    return {
        {"mapped_bone_count", Avatar.MappedBoneCount()},
        {"reference_hips_height_m", Avatar.ReferenceHipsHeightM},
        {"total_height_m", Avatar.TotalHeightM},
        {"bones", std::move(MappedBones)},
    };
}

core::Json RetargetBindingsToJson(const AnimationCacheRuntimeComponent& State) {
    core::Json RetargetArray = core::Json::MakeArray();
    if (State.GraphClips == nullptr) {
        return RetargetArray;
    }
    for (const auto& [ClipKey, Slot] : State.GraphClips->Leases) {
        if (Slot.RigPair) {
            RetargetArray.PushBack({
                {"clip", ClipKey},
                {"source_skeleton", Slot.SourceSkeletonPath},
                {"hips_height_scale", Slot.RigPair->HipsHeightScale},
                {"identity_pass_through", Slot.RigPair->IsIdentityPassThrough},
            });
        }
    }
    return RetargetArray;
}

core::Json SpringBonesToJson(
    const world::World& TargetWorld,
    world::EntityId Entity,
    world::EntityId StateEntity,
    const AnimationCacheRuntimeComponent& State
) {
    const auto* SpringComponent = TargetWorld.TryGet<SpringBoneComponent>(Entity);
    const SpringBoneRig& SpringRig = State.SpringRig;
    const auto* SpringRun = TargetWorld.TryGet<SpringBoneRuntimeComponent>(StateEntity);
    const SpringBoneSimState NoSimulation{};
    const SpringBoneSimState& SpringSim = SpringRun != nullptr ? SpringRun->Simulation : NoSimulation;
    const bool AvatarHasSprings = State.Avatar != nullptr && !State.Avatar->SpringBones.IsEmpty();
    return {
        {"has_component", SpringComponent != nullptr},
        {"enabled",
         SpringComponent != nullptr && SpringComponent->Enabled &&
             TargetWorld.GetTuning<SpringBoneTuningParams>().Enabled && AvatarHasSprings},
        {"avatar_spring_count", AvatarHasSprings ? State.Avatar->SpringBones.Springs.size() : 0ULL},
        {"avatar_joint_count", AvatarHasSprings ? State.Avatar->SpringBones.TotalJointCount() : 0u},
        {"chain_count", SpringRig.ChainCount},
        {"joint_count", SpringRig.SimJoints.size()},
        {"collider_count", SpringRig.Colliders.size()},
        {"simulating", SpringSim.SimInitialized},
        {"last_substeps", SpringSim.LastSubsteps},
        {"reset_count", SpringSim.ResetCount},
        {"last_penetrations", SpringSim.LastPenetrations},
        {"last_angle_clamps", SpringSim.LastAngleClamps},
        {"last_max_angular_speed_rad_per_s", SpringSim.LastMaxAngularSpeedRadPerSec},
        {"tuning_revision", TargetWorld.GetTuningRevision<SpringBoneTuningParams>()},
    };
}

}  // namespace

core::Json AnimationEngine::InspectEntity(const world::World& TargetWorld, world::EntityId Entity) {
    if (!TargetWorld.IsAlive(Entity)) {
        return core::Json{
            {"subsystem", "plana::anim::AnimationEngine"},
            {"alive", false},
        };
    }

    const auto* const DirectState = TargetWorld.TryGet<AnimationCacheRuntimeComponent>(Entity);
    const AnimationCacheRuntimeComponent* EffectiveState = FindShownCache(TargetWorld, Entity);
    const world::EntityId StateEntity =
        (DirectState != nullptr && DirectState->Leader.IsSet() && EffectiveState != DirectState)
        ? TargetWorld.Resolve(DirectState->Leader)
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

    if (DirectState != nullptr && DirectState->Leader.IsSet()) {
        Out["leader_uuid"] = DirectState->Leader.Id.ToString();
        Out["leader_name"] = ReadEntityName(TargetWorld.Resolve(DirectState->Leader));
    }

    const auto* Animator = TargetWorld.TryGet<AnimatorComponent>(Entity);
    const auto* FootComponent = TargetWorld.TryGet<FootPlacementComponent>(Entity);
    const auto* FootRun = TargetWorld.TryGet<FootPlacementRuntimeComponent>(Entity);
    const auto* LookAtComponent = TargetWorld.TryGet<LookAtIkComponent>(Entity);
    const auto* HandComponent = TargetWorld.TryGet<HandIkComponent>(Entity);

    if (EffectiveState != nullptr && Run != nullptr) {
        Out["active_state"] = core::EnumName(Run->ActiveState);
        Out["active_custom_state"] = std::string(Run->ActiveCustomStateName.GetText());
        Out["active_clip"] = EffectiveState->LastActiveClipPath;
        Out["landing_clip"] = EffectiveState->LastLandingClipPath;
        Out["ragdoll_driven"] = Run->RagdollDriven;
        Out["state_local_time_sec"] = Run->StateLocalTimeSec;
        Out["skeleton_path"] = EffectiveState->SkeletonPath;
        Out["avatar_path"] = EffectiveState->CachedAvatarPath;
        Out["evaluated_joint_count"] = MeshRun != nullptr ? MeshRun->SkinningMatrices.size() : 0U;
        Out["inertialization_active"] = Run->Inertialization.Active;
        AdjustmentsToJson(*Run, Out);
        Out["motion_matching"] = MotionMatchingToJson(
            *Run,
            EffectiveState->GraphClips != nullptr ? EffectiveState->GraphClips->Motion.get() : nullptr
        );
        Out["mmd_rig"] = {
            {"ik_chains_solved", EffectiveState->MmdStats.IkChainsSolved},
            {"ik_chains_disabled", EffectiveState->MmdStats.IkChainsDisabled},
            {"appends_applied", EffectiveState->MmdStats.AppendsApplied},
            {"max_ik_error_m", EffectiveState->MmdStats.MaxIkErrorM},
        };

        Out["blend_space_2d"] = BlendSpaceToJson(*EffectiveState);
        if (EffectiveState->Avatar) {
            Out["avatar"] = AvatarToJson(*EffectiveState->Avatar, FindModelSpaceMatrices(TargetWorld, Entity));
        }
        Out["retarget_bindings"] = RetargetBindingsToJson(*EffectiveState);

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

        Out["spring_bones"] = SpringBonesToJson(TargetWorld, Entity, StateEntity, *EffectiveState);
    }

    if (Animator != nullptr && Run != nullptr) {
        Out["upper_body_layer"] = {
            {"action", std::string(Run->TargetUpperBodyAction.GetText())},
            {"weight", Run->TargetUpperBodyWeight},
            {"one_shot", !Run->UpperBodyActionName.IsEmpty()},
            {"time_sec", Run->UpperBodyTimeSec},
        };
    }

    const bool FootActive = FootComponent != nullptr && FootComponent->Enabled && FootRun != nullptr && FootRun->Active;
    Out["ik_state"] = {
        {"foot_placement_active", FootActive},
        {"foot_ik_weight", FootActive ? FootRun->Weight : 0.0f},
        {"pelvis_height_offset_m", (FootRun != nullptr) ? FootRun->PelvisHeightOffsetM : 0.0f},
        {"look_at_weight", (LookAtComponent != nullptr) ? LookAtComponent->Weight : 0.0f},
        {"hand_ik_weight", (HandComponent != nullptr) ? HandComponent->Weight : 0.0f},
    };

    return Out;
}

}  // namespace plana::anim
