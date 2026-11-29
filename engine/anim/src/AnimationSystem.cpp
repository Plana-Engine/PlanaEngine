#include "plana/anim/AnimationSystem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>

#include "plana/core/Profiler.h"
#include "plana/core/Timer.h"

namespace plana::anim {

namespace {

[[nodiscard]] core::Quat ReadQuatAt(std::span<const f32> Values, u32 BaseFloatIdx) noexcept {
    const core::Quat Raw{
        Values[BaseFloatIdx + 3u],
        Values[BaseFloatIdx + 0u],
        Values[BaseFloatIdx + 1u],
        Values[BaseFloatIdx + 2u],
    };
    if (!std::isfinite(Raw.w) || !std::isfinite(Raw.x) || !std::isfinite(Raw.y) ||
        !std::isfinite(Raw.z)) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    const f32 LenSq = glm::dot(Raw, Raw);
    return (LenSq > 1e-8f) ? (Raw / std::sqrt(LenSq)) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
}

[[nodiscard]] core::Vec3 ReadVec3At(std::span<const f32> Values, u32 BaseFloatIdx) noexcept {
    const core::Vec3 Raw{
        Values[BaseFloatIdx + 0u],
        Values[BaseFloatIdx + 1u],
        Values[BaseFloatIdx + 2u],
    };
    if (!std::isfinite(Raw.x) || !std::isfinite(Raw.y) || !std::isfinite(Raw.z)) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    return Raw;
}

[[nodiscard]] core::Quat SlerpShortest(const core::Quat& Qa, const core::Quat& Qb,
                                       f32 Alpha) noexcept {
    const f32 T = std::clamp(Alpha, 0.0f, 1.0f);
    const core::Quat AdjustedB = (glm::dot(Qa, Qb) < 0.0f) ? -Qb : Qb;
    return glm::normalize(glm::slerp(Qa, AdjustedB, T));
}

void InitializeBindPose(const asset::SkeletonAssetData& Skeleton,
                        std::vector<JointLocalTransform>& OutLocalPoses) {
    OutLocalPoses.resize(Skeleton.Joints.size());
    for (usize JIdx = 0; JIdx < Skeleton.Joints.size(); ++JIdx) {
        const asset::SkeletonJointDesc& Joint = Skeleton.Joints[JIdx];
        OutLocalPoses[JIdx] = JointLocalTransform{
            .Translation = Joint.BindTranslation,
            .Rotation = Joint.BindRotation,
            .Scale = Joint.BindScale,
        };
    }
}

struct ClipLeaseSlot {
    std::string Path;
    asset::AnimationLease Lease;
};

asset::AnimationAssetPtr ResolveClipLease(asset::AssetManager& Assets, ClipLeaseSlot& Slot,
                                          std::string_view LogicalPath, bool WaitIfLoading) {
    if (LogicalPath.empty()) {
        Slot.Lease.Reset();
        Slot.Path.clear();
        return nullptr;
    }

    if (Slot.Path != LogicalPath || !Slot.Lease.IsValid() ||
        Assets.GetAnimationState(Slot.Lease) == asset::AssetLoadState::Unloaded) {
        Slot.Path = std::string(LogicalPath);
        Slot.Lease = Assets.AdoptLease(WaitIfLoading ? Assets.LoadAnimationSync(LogicalPath)
                                                     : Assets.RequestAnimationAsync(LogicalPath));
    } else if (WaitIfLoading &&
               Assets.GetAnimationState(Slot.Lease) == asset::AssetLoadState::Loading) {
        Assets.WaitAllPending();
    }

    if (!Slot.Lease.IsValid()) {
        return nullptr;
    }
    return Assets.GetAnimation(Slot.Lease);
}

}  // namespace

void SampleAnimationClip(const asset::SkeletonAssetData& Skeleton,
                         const asset::AnimationAssetData& Clip, f32 TimeSeconds, bool Looping,
                         std::vector<JointLocalTransform>& OutLocalPoses) {
    InitializeBindPose(Skeleton, OutLocalPoses);
    if (Skeleton.Joints.empty() || Clip.Channels.empty()) {
        return;
    }

    const f32 SafeTime = std::isfinite(TimeSeconds) ? TimeSeconds : 0.0f;
    f32 EvalTime = 0.0f;
    if (std::isfinite(Clip.DurationSeconds) && Clip.DurationSeconds > 1e-5f) {
        if (Looping) {
            EvalTime = std::fmod(SafeTime, Clip.DurationSeconds);
            if (EvalTime < 0.0f) {
                EvalTime += Clip.DurationSeconds;
            }
        } else {
            EvalTime = std::clamp(SafeTime, 0.0f, Clip.DurationSeconds);
        }
    }
    if (!std::isfinite(EvalTime)) {
        EvalTime = 0.0f;
    }

    for (const asset::AnimationChannelBinaryDesc& Ch : Clip.Channels) {
        if (Ch.SampleCount == 0 || Ch.TargetJointIndex >= OutLocalPoses.size()) {
            continue;
        }
        const u32 Stride =
            (Ch.TargetProperty == asset::AnimationTargetProperty::Rotation) ? 4u : 3u;
        if (static_cast<u64>(Ch.FirstTimeIndex) + Ch.SampleCount > Clip.KeyframeTimes.size() ||
            static_cast<u64>(Ch.FirstValueIndex) + static_cast<u64>(Ch.SampleCount) * Stride >
                Clip.KeyframeValues.size()) {
            continue;
        }

        const std::span<const f32> Times(Clip.KeyframeTimes.data() + Ch.FirstTimeIndex,
                                         Ch.SampleCount);

        u32 Frame0 = 0;
        u32 Frame1 = 0;
        f32 Alpha = 0.0f;

        if (Ch.SampleCount == 1 || EvalTime <= Times.front()) {
            Frame0 = 0;
            Frame1 = 0;
        } else if (EvalTime >= Times.back()) {
            Frame0 = Ch.SampleCount - 1u;
            Frame1 = Frame0;
        } else {
            const auto UpperIt = std::ranges::upper_bound(Times, EvalTime);
            const auto RawDist = static_cast<u32>(std::distance(Times.begin(), UpperIt));
            Frame1 = std::clamp(RawDist, 1u, Ch.SampleCount - 1u);
            Frame0 = Frame1 - 1u;
            const f32 Span = Times[Frame1] - Times[Frame0];
            if (Ch.Interpolation != asset::AnimationInterpolation::Step && std::isfinite(Span) &&
                Span > 1e-6f) {
                Alpha = std::clamp((EvalTime - Times[Frame0]) / Span, 0.0f, 1.0f);
            }
        }

        JointLocalTransform& TargetJoint = OutLocalPoses[Ch.TargetJointIndex];
        const u32 ValBase0 = Ch.FirstValueIndex + Frame0 * Stride;
        const u32 ValBase1 = Ch.FirstValueIndex + Frame1 * Stride;

        switch (Ch.TargetProperty) {
            case asset::AnimationTargetProperty::Translation: {
                const core::Vec3 V0 = ReadVec3At(Clip.KeyframeValues, ValBase0);
                const core::Vec3 V1 = ReadVec3At(Clip.KeyframeValues, ValBase1);
                TargetJoint.Translation = glm::mix(V0, V1, Alpha);
                break;
            }
            case asset::AnimationTargetProperty::Rotation: {
                const core::Quat Q0 = ReadQuatAt(Clip.KeyframeValues, ValBase0);
                const core::Quat Q1 = ReadQuatAt(Clip.KeyframeValues, ValBase1);
                TargetJoint.Rotation = SlerpShortest(Q0, Q1, Alpha);
                break;
            }
            case asset::AnimationTargetProperty::Scale: {
                const core::Vec3 S0 = ReadVec3At(Clip.KeyframeValues, ValBase0);
                const core::Vec3 S1 = ReadVec3At(Clip.KeyframeValues, ValBase1);
                TargetJoint.Scale = glm::mix(S0, S1, Alpha);
                break;
            }
            default:
                break;
        }
    }
}

void BlendLocalPoses(std::span<const JointLocalTransform> PoseA,
                     std::span<const JointLocalTransform> PoseB, f32 Alpha,
                     std::vector<JointLocalTransform>& OutBlended) {
    const usize Count = std::min(PoseA.size(), PoseB.size());
    OutBlended.resize(Count);
    const f32 T = std::clamp(Alpha, 0.0f, 1.0f);
    for (usize Idx = 0; Idx < Count; ++Idx) {
        OutBlended[Idx].Translation = glm::mix(PoseA[Idx].Translation, PoseB[Idx].Translation, T);
        OutBlended[Idx].Rotation = SlerpShortest(PoseA[Idx].Rotation, PoseB[Idx].Rotation, T);
        OutBlended[Idx].Scale = glm::mix(PoseA[Idx].Scale, PoseB[Idx].Scale, T);
    }
}

struct EntityAnimRuntimeState {
    EvaluatedSkeletonPose Pose{};
    LocomotionAnimState ActiveState = LocomotionAnimState::Grounded;
    LocomotionAnimState PrevState = LocomotionAnimState::Grounded;
    bool StateInitialized = false;
    f32 StateTransitionElapsed = 1.0f;
    i32 CachedLeftThigh = -2;
    i32 CachedLeftCalf = -2;
    i32 CachedLeftFoot = -2;
    i32 CachedRightThigh = -2;
    i32 CachedRightCalf = -2;
    i32 CachedRightFoot = -2;
    std::string CachedSkeletonPath;
    asset::SkeletonLease SkeletonLease;
    std::array<ClipLeaseSlot, 6> ClipLeases{};
};

struct AnimationSystem::ImplState {
    world::WorldLifecycleSubscription WorldDestroyedSub;
    std::unordered_map<u64, EntityAnimRuntimeState> RuntimeStates;
    u64 StepsExecuted = 0;
    u32 LastEvaluatedEntities = 0;
    u32 LastEvaluatedJoints = 0;
    f64 LastStepDurationMs = 0.0;
};

AnimationSystem::AnimationSystem() : Impl(std::make_unique<ImplState>()) {}

AnimationSystem::~AnimationSystem() {
    if (Impl) {
        Impl->WorldDestroyedSub.Reset();
        Impl->RuntimeStates.clear();
    }
}

void AnimationSystem::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<SkeletalMeshComponent>();
    TargetWorld.RegisterComponent<AnimatorComponent>();
}

void AnimationSystem::BindWorldLifecycle(world::World& TargetWorld) {
    if (!Impl) {
        return;
    }
    Impl->WorldDestroyedSub = TargetWorld.SubscribeEntityDestroyed(
        [this](world::World& /*SourceWorld*/, world::EntityId DestroyedEntity,
               const core::Uuid& /*Id*/) {
            if (Impl) {
                Impl->RuntimeStates.erase(DestroyedEntity.Pack64());
            }
        });
}

void AnimationSystem::ResetState() {
    if (Impl) {
        Impl->RuntimeStates.clear();
        Impl->LastEvaluatedEntities = 0;
        Impl->LastEvaluatedJoints = 0;
    }
}

namespace {

struct EvalWorkItem {
    world::EntityId Entity{};
    SkeletalMeshComponent* SkelMesh = nullptr;
    AnimatorComponent* Animator = nullptr;
    EntityAnimRuntimeState* State = nullptr;
    asset::SkeletonAssetPtr Skeleton;
    asset::AnimationAssetPtr SingleClip;
    asset::AnimationAssetPtr IdleClip;
    asset::AnimationAssetPtr WalkClip;
    asset::AnimationAssetPtr RunClip;
    asset::AnimationAssetPtr JumpClip;
    asset::AnimationAssetPtr DrivingClip;
};

void EvaluateSingleWorkItem(EvalWorkItem& Item, f32 DeltaSeconds) {
    EntityAnimRuntimeState& State = *Item.State;
    const asset::SkeletonAssetData& Skel = *Item.Skeleton;

    if (Item.Animator == nullptr) {
        InitializeBindPose(Skel, State.Pose.LocalPoses);
        ComputeModelAndSkinningMatrices(Skel, State.Pose.LocalPoses, State.Pose.ModelSpaceMatrices,
                                        State.Pose.SkinningMatrices);
        return;
    }

    AnimatorComponent& Anim = *Item.Animator;
    if (!std::isfinite(Anim.CurrentTimeSeconds)) {
        Anim.CurrentTimeSeconds = 0.0f;
    }
    if (!std::isfinite(Anim.NormalizedPhase)) {
        Anim.NormalizedPhase = 0.0f;
    }

    const f32 SafeSpeed = std::isfinite(Anim.PlaybackSpeed) ? Anim.PlaybackSpeed : 1.0f;
    const f32 SafeDt = (Anim.Playing && std::isfinite(DeltaSeconds) && DeltaSeconds > 0.0f)
                           ? (DeltaSeconds * SafeSpeed)
                           : 0.0f;
    Anim.CurrentTimeSeconds += SafeDt;
    // Keep CurrentTimeSeconds bounded over multi-hour sessions so float32 precision stays sub-ms.
    if (std::abs(Anim.CurrentTimeSeconds) > 86400.0f) {
        Anim.CurrentTimeSeconds = std::fmod(Anim.CurrentTimeSeconds, 3600.0f);
    }

    Anim.NormalizedPhase = std::fmod(Anim.NormalizedPhase, 1.0f);
    if (Anim.NormalizedPhase < 0.0f) {
        Anim.NormalizedPhase += 1.0f;
    }

    auto EvaluatePosture = [&](LocomotionAnimState Posture,
                               std::vector<JointLocalTransform>& OutPose) {
        if (Posture == LocomotionAnimState::SitDriving && Item.DrivingClip != nullptr) {
            SampleAnimationClip(Skel, *Item.DrivingClip, Anim.CurrentTimeSeconds, true, OutPose);
            return;
        }
        if (Posture == LocomotionAnimState::Jumping && Item.JumpClip != nullptr) {
            SampleAnimationClip(Skel, *Item.JumpClip, Anim.CurrentTimeSeconds, Anim.Looping,
                                OutPose);
            return;
        }

        // Grounded 1D speed blend: Idle <-> Walk <-> Run (phase-synchronized stride!).
        const f32 Speed =
            std::isfinite(Anim.LocomotionSpeedMps) ? std::max(0.0f, Anim.LocomotionSpeedMps) : 0.0f;
        const f32 WalkRef = std::max(0.2f, Anim.WalkReferenceSpeedMps);
        const f32 RunRef = std::max(WalkRef + 0.2f, Anim.RunReferenceSpeedMps);

        if (Speed <= 0.05f || (Item.WalkClip == nullptr && Item.RunClip == nullptr)) {
            if (Item.IdleClip != nullptr) {
                SampleAnimationClip(Skel, *Item.IdleClip, Anim.CurrentTimeSeconds, true, OutPose);
            } else {
                InitializeBindPose(Skel, OutPose);
            }
            return;
        }

        if (Speed <= WalkRef) {
            const f32 Alpha = std::clamp(Speed / WalkRef, 0.0f, 1.0f);
            std::vector<JointLocalTransform> IdlePose;
            std::vector<JointLocalTransform> WalkPose;
            if (Item.IdleClip != nullptr) {
                SampleAnimationClip(Skel, *Item.IdleClip, Anim.CurrentTimeSeconds, true, IdlePose);
            } else {
                InitializeBindPose(Skel, IdlePose);
            }
            if (Item.WalkClip != nullptr) {
                const f32 WalkTime = Anim.NormalizedPhase * Item.WalkClip->DurationSeconds;
                SampleAnimationClip(Skel, *Item.WalkClip, WalkTime, true, WalkPose);
            } else {
                WalkPose = IdlePose;
            }
            BlendLocalPoses(IdlePose, WalkPose, Alpha, OutPose);
        } else {
            const f32 Alpha = std::clamp((Speed - WalkRef) / (RunRef - WalkRef), 0.0f, 1.0f);
            std::vector<JointLocalTransform> WalkPose;
            std::vector<JointLocalTransform> RunPose;
            if (Item.WalkClip != nullptr) {
                const f32 WalkTime = Anim.NormalizedPhase * Item.WalkClip->DurationSeconds;
                SampleAnimationClip(Skel, *Item.WalkClip, WalkTime, true, WalkPose);
            } else {
                InitializeBindPose(Skel, WalkPose);
            }
            if (Item.RunClip != nullptr) {
                const f32 RunTime = Anim.NormalizedPhase * Item.RunClip->DurationSeconds;
                SampleAnimationClip(Skel, *Item.RunClip, RunTime, true, RunPose);
            } else {
                RunPose = WalkPose;
            }
            BlendLocalPoses(WalkPose, RunPose, Alpha, OutPose);
        }
    };

    if (Anim.Mode == AnimPlaybackMode::SingleClip) {
        if (Item.SingleClip != nullptr) {
            SampleAnimationClip(Skel, *Item.SingleClip, Anim.CurrentTimeSeconds, Anim.Looping,
                                State.Pose.LocalPoses);
        } else {
            InitializeBindPose(Skel, State.Pose.LocalPoses);
        }
    } else {
        const f32 WalkDur = (Item.WalkClip != nullptr && Item.WalkClip->DurationSeconds > 0.05f)
                                ? Item.WalkClip->DurationSeconds
                                : 1.0f;
        const f32 RunDur = (Item.RunClip != nullptr && Item.RunClip->DurationSeconds > 0.05f)
                               ? Item.RunClip->DurationSeconds
                               : 0.65f;
        const f32 WalkRef = std::max(0.2f, Anim.WalkReferenceSpeedMps);
        const f32 RunRef = std::max(WalkRef + 0.2f, Anim.RunReferenceSpeedMps);
        const f32 RunRatio =
            std::clamp((Anim.LocomotionSpeedMps - WalkRef) / (RunRef - WalkRef), 0.0f, 1.0f);
        const f32 EffectiveCycleDur = glm::mix(WalkDur, RunDur, RunRatio);
        if (EffectiveCycleDur > 1e-4f && std::abs(SafeDt) > 0.0f) {
            Anim.NormalizedPhase =
                std::fmod(Anim.NormalizedPhase + (SafeDt / EffectiveCycleDur), 1.0f);
            if (Anim.NormalizedPhase < 0.0f) {
                Anim.NormalizedPhase += 1.0f;
            }
        }

        if (!State.StateInitialized) {
            State.ActiveState = Anim.LocomotionState;
            State.PrevState = Anim.LocomotionState;
            State.StateTransitionElapsed = 1.0f;
            State.StateInitialized = true;
        } else if (Anim.LocomotionState != State.ActiveState) {
            State.PrevState = State.ActiveState;
            State.ActiveState = Anim.LocomotionState;
            State.StateTransitionElapsed = 0.0f;
        } else if (Anim.Playing && DeltaSeconds > 0.0f) {
            State.StateTransitionElapsed += DeltaSeconds;
        }

        EvaluatePosture(State.ActiveState, State.Pose.LocalPoses);
        const f32 BlendDur = std::max(0.0f, Anim.StateBlendDuration);
        if (State.PrevState != State.ActiveState && BlendDur > 1e-4f &&
            State.StateTransitionElapsed < BlendDur) {
            std::vector<JointLocalTransform> PrevPosturePose;
            EvaluatePosture(State.PrevState, PrevPosturePose);
            const f32 CrossAlpha = std::clamp(State.StateTransitionElapsed / BlendDur, 0.0f, 1.0f);
            std::vector<JointLocalTransform> Blended;
            BlendLocalPoses(PrevPosturePose, State.Pose.LocalPoses, CrossAlpha, Blended);
            State.Pose.LocalPoses = std::move(Blended);
        }
    }

    ComputeModelAndSkinningMatrices(Skel, State.Pose.LocalPoses, State.Pose.ModelSpaceMatrices,
                                    State.Pose.SkinningMatrices);

    if (Anim.EnableFootIk && Anim.FootIkWeight > 1e-3f) {
        if (State.CachedLeftThigh >= 0 && State.CachedLeftCalf >= 0 && State.CachedLeftFoot >= 0) {
            SolveTwoBoneIk(Skel, State.Pose.LocalPoses, State.Pose.ModelSpaceMatrices,
                           State.Pose.SkinningMatrices,
                           TwoBoneIkTarget{
                               .Enabled = true,
                               .RootJointIndex = State.CachedLeftThigh,
                               .MidJointIndex = State.CachedLeftCalf,
                               .EndJointIndex = State.CachedLeftFoot,
                               .TargetModelPos = Anim.LeftFootTargetModel,
                               .PoleVectorModelDir = core::Vec3{0.0f, 0.0f, 1.0f},
                               .Weight = Anim.FootIkWeight,
                           });
        }
        if (State.CachedRightThigh >= 0 && State.CachedRightCalf >= 0 &&
            State.CachedRightFoot >= 0) {
            SolveTwoBoneIk(Skel, State.Pose.LocalPoses, State.Pose.ModelSpaceMatrices,
                           State.Pose.SkinningMatrices,
                           TwoBoneIkTarget{
                               .Enabled = true,
                               .RootJointIndex = State.CachedRightThigh,
                               .MidJointIndex = State.CachedRightCalf,
                               .EndJointIndex = State.CachedRightFoot,
                               .TargetModelPos = Anim.RightFootTargetModel,
                               .PoleVectorModelDir = core::Vec3{0.0f, 0.0f, 1.0f},
                               .Weight = Anim.FootIkWeight,
                           });
        }
    }
}

bool PopulateEvalWorkItem(world::World& TargetWorld, asset::AssetManager& Assets,
                          world::EntityId Entity, SkeletalMeshComponent& SkelMesh,
                          EntityAnimRuntimeState& State, bool WaitForAssets,
                          EvalWorkItem& OutItem) {
    if (!SkelMesh.Visible || SkelMesh.SkeletonAssetPath.empty()) {
        return false;
    }

    if (State.CachedSkeletonPath != SkelMesh.SkeletonAssetPath || !State.SkeletonLease.IsValid() ||
        Assets.GetSkeletonState(State.SkeletonLease) == asset::AssetLoadState::Unloaded) {
        State.CachedSkeletonPath = SkelMesh.SkeletonAssetPath;
        State.SkeletonLease = Assets.AdoptLease(
            WaitForAssets ? Assets.LoadSkeletonSync(SkelMesh.SkeletonAssetPath)
                          : Assets.RequestSkeletonAsync(SkelMesh.SkeletonAssetPath));
        State.CachedLeftThigh = -2;
    } else if (WaitForAssets &&
               Assets.GetSkeletonState(State.SkeletonLease) == asset::AssetLoadState::Loading) {
        Assets.WaitAllPending();
    }

    if (!State.SkeletonLease.IsValid()) {
        return false;
    }
    asset::SkeletonAssetPtr SkeletonPtr = Assets.GetSkeleton(State.SkeletonLease);
    if (!SkeletonPtr || SkeletonPtr->Joints.empty()) {
        return false;
    }

    if (State.CachedLeftThigh == -2) {
        State.CachedLeftThigh = SkeletonPtr->FindJointIndexByName("LeftThigh");
        State.CachedLeftCalf = SkeletonPtr->FindJointIndexByName("LeftCalf");
        State.CachedLeftFoot = SkeletonPtr->FindJointIndexByName("LeftFoot");
        State.CachedRightThigh = SkeletonPtr->FindJointIndexByName("RightThigh");
        State.CachedRightCalf = SkeletonPtr->FindJointIndexByName("RightCalf");
        State.CachedRightFoot = SkeletonPtr->FindJointIndexByName("RightFoot");
    }

    auto* AnimComp = TargetWorld.TryGet<AnimatorComponent>(Entity);
    OutItem.Entity = Entity;
    OutItem.SkelMesh = &SkelMesh;
    OutItem.Animator = AnimComp;
    OutItem.State = &State;
    OutItem.Skeleton = std::move(SkeletonPtr);

    if (AnimComp != nullptr) {
        if (AnimComp->Mode == AnimPlaybackMode::SingleClip) {
            OutItem.SingleClip = ResolveClipLease(Assets, State.ClipLeases[0],
                                                  AnimComp->ClipAssetPath, WaitForAssets);
        } else {
            OutItem.IdleClip = ResolveClipLease(Assets, State.ClipLeases[1], AnimComp->IdleClipPath,
                                                WaitForAssets);
            OutItem.WalkClip = ResolveClipLease(Assets, State.ClipLeases[2], AnimComp->WalkClipPath,
                                                WaitForAssets);
            OutItem.RunClip =
                ResolveClipLease(Assets, State.ClipLeases[3], AnimComp->RunClipPath, WaitForAssets);
            OutItem.JumpClip = ResolveClipLease(Assets, State.ClipLeases[4], AnimComp->JumpClipPath,
                                                WaitForAssets);
            OutItem.DrivingClip = ResolveClipLease(Assets, State.ClipLeases[5],
                                                   AnimComp->DrivingClipPath, WaitForAssets);
        }
    }
    return true;
}

}  // namespace

void AnimationSystem::Step(world::World& TargetWorld, asset::AssetManager& Assets,
                           core::JobSystem& Jobs, f32 DeltaSeconds, bool WaitForAssets) {
    PLANA_PROFILE_SCOPE("AnimationSystem::Step");
    core::Timer StepTimer;

    std::vector<EvalWorkItem> WorkItems;
    TargetWorld.EachDeterministic<SkeletalMeshComponent>(
        [&](world::EntityId Entity, SkeletalMeshComponent& SkelMesh) {
            EntityAnimRuntimeState& State = Impl->RuntimeStates[Entity.Pack64()];
            EvalWorkItem Item{};
            if (PopulateEvalWorkItem(TargetWorld, Assets, Entity, SkelMesh, State, WaitForAssets,
                                     Item)) {
                WorkItems.push_back(std::move(Item));
            }
        });

    if (WorkItems.size() >= 4u && Jobs.IsInitialized()) {
        const core::JobHandle Batch =
            Jobs.ParallelFor(static_cast<u32>(WorkItems.size()), 2u, [&](u32 Begin, u32 End) {
                for (u32 Idx = Begin; Idx < End; ++Idx) {
                    EvaluateSingleWorkItem(WorkItems[Idx], DeltaSeconds);
                }
            });
        Jobs.Wait(Batch);
    } else {
        for (EvalWorkItem& Item : WorkItems) {
            EvaluateSingleWorkItem(Item, DeltaSeconds);
        }
    }

    u32 TotalJoints = 0;
    for (const EvalWorkItem& Item : WorkItems) {
        TotalJoints += static_cast<u32>(Item.State->Pose.SkinningMatrices.size());
    }

    Impl->LastEvaluatedEntities = static_cast<u32>(WorkItems.size());
    Impl->LastEvaluatedJoints = TotalJoints;
    Impl->LastStepDurationMs = StepTimer.ElapsedMillis();
    ++Impl->StepsExecuted;
}

std::span<const core::Mat4> AnimationSystem::FindSkinningPalette(
    world::EntityId Entity) const noexcept {
    if (!Impl || !Entity.IsValid()) {
        return {};
    }
    const auto Found = Impl->RuntimeStates.find(Entity.Pack64());
    if (Found == Impl->RuntimeStates.end()) {
        return {};
    }
    return Found->second.Pose.SkinningMatrices;
}

nlohmann::json AnimationSystem::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::anim::AnimationSystem"},
        {"steps_executed", Impl ? Impl->StepsExecuted : 0ULL},
        {"tracked_entities", Impl ? Impl->RuntimeStates.size() : 0ULL},
        {"last_evaluated_entities", Impl ? Impl->LastEvaluatedEntities : 0u},
        {"last_evaluated_joints", Impl ? Impl->LastEvaluatedJoints : 0u},
        {"last_step_ms", Impl ? Impl->LastStepDurationMs : 0.0},
    };
}

}  // namespace plana::anim
