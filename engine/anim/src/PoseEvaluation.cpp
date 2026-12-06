#include "AnimationEvaluation.h"
#include "plana/core/EnumNames.h"

namespace plana::anim {

namespace {

// Root follow shows the body YawLagRad off the capsule's facing: the spine chain turns a share of it back (the torso
// leads a fast capsule turn while the legs keep the clip's steps), split evenly over its joints about the model up
// axis.
void LeadTorsoTowardFacing(EvaluationWorkItem& Item, f32 YawLagRad) {
    const MotionMatchingDescription* Settings = Item.MotionSettings;
    if (Settings == nullptr || Settings->TorsoLeadRatio <= 0.0f) {
        return;
    }
    const EntityAnimationRuntimeState& State = *Item.State;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    std::vector<JointLocalTransform>& Poses = Item.Carried->LocalPoses;
    std::array<i32, 3> Chain{State.Joints.Spine, State.Joints.Chest, State.Joints.UpperChest};
    const std::ptrdiff_t Valid = std::ranges::count_if(Chain, [&](i32 Joint) {
        return Joint >= 0 && std::cmp_less(Joint, Poses.size()) &&
            Skeleton.Joints[static_cast<usize>(Joint)].ParentIndex >= 0;
    });
    if (Valid == 0) {
        return;
    }
    const f32 MaxRad = glm::radians(Settings->MaxTorsoLeadDeg);
    const f32 TotalRad = std::clamp(-YawLagRad * Settings->TorsoLeadRatio, -MaxRad, MaxRad);
    const core::Quat Twist = glm::angleAxis(TotalRad / static_cast<f32>(Valid), core::Vec3{0.0f, 1.0f, 0.0f});
    AnimationWorkerScratch& Scratch = WorkerScratch();
    ComputeModelAndSkinningMatrices(
        Skeleton,
        Poses,
        Scratch.SourceModelMatrices,
        Item.State->SkinningMatrices,
        Scratch.VisitState
    );
    // A model-space turn about +Y at each joint: Local' = inverse(Parent) * Twist * Parent * Local. Turns about the
    // same axis commute, so the parents' rotations from before the twist give the summed turn down the chain.
    for (const i32 Joint : Chain) {
        if (Joint < 0 || std::cmp_greater_equal(Joint, Poses.size())) {
            continue;
        }
        const i32 Parent = Skeleton.Joints[static_cast<usize>(Joint)].ParentIndex;
        if (Parent < 0) {
            continue;
        }
        const core::Quat ParentRotation = core::SafeNormalizeQuat(
            glm::quat_cast(core::Mat3(Scratch.SourceModelMatrices[static_cast<usize>(Parent)]))
        );
        JointLocalTransform& Local = Poses[static_cast<usize>(Joint)];
        Local.Rotation =
            core::SafeNormalizeQuat(glm::inverse(ParentRotation) * Twist * ParentRotation * Local.Rotation);
    }
}

// Blends a LocomotionState change (inertialization): fades the offset from the pose last shown (FrozenTransitionPose)
// to the new state's pose.
void BlendStateTransition(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    AnimationRuntimeComponent& Run = *Item.Carried;
    const AnimatorComponent& Animation = *Item.Animator;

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
        Run.MotionMatching.OwnsTransition = false;
    }
    const f32 HalfLifeSec = std::max(
        0.0f,
        (Run.TurnAround.OwnsTransition && Item.GraphProfile != nullptr) ? Item.GraphProfile->TurnAround.BlendHalfLifeSec
                                                                        : Animation.TransitionHalfLifeSec
    );
    std::vector<f32>& JointHalfLifeSec = WorkerScratch().BoneMask;
    JointHalfLifeSec.clear();
    if (Run.Inertialization.Active && !Run.TurnAround.OwnsTransition && Run.MotionMatching.OwnsTransition &&
        Item.MotionSettings != nullptr && Item.MotionSettings->UpperBodyJumpHalfLifeSec > 0.0f) {
        // A motion matching jump: the upper body (by the upper-body layer's feathering) settles more slowly.
        BuildUpperBodyBoneMask(
            *Item.Skeleton,
            Item.State->Avatar.get(),
            Item.UpperSpineFeather,
            Item.UpperChestFeather,
            JointHalfLifeSec
        );
        for (f32& Value : JointHalfLifeSec) {
            Value = glm::mix(HalfLifeSec, Item.MotionSettings->UpperBodyJumpHalfLifeSec, Value);
        }
    }
    StepPoseInertialization(Run.Inertialization, JointHalfLifeSec, HalfLifeSec, SafeDeltaSec);
    ApplyPoseInertialization(Run.Inertialization, Run.LocalPoses);
}

// Samples the base pose for the active state, then root motion, the state transition, upper-body layer, MMD rig and IK.
void EvaluateAnimatedPose(
    EvaluationWorkItem& Item,
    f32 SafeDeltaSec,
    f32 PreviousGlobalTime,
    f32 PreviousNormalizedPhase
) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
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

    MmdIkEnabledScratch().clear();
    if (Animation.Mode == AnimationPlaybackMode::SingleClip) {
        // VMD IK on / off keys of a clip cooked for this skeleton (not retargeted).
        if (!Skeleton.MmdRig.IkChains.empty() && Item.SingleClip.Clip && !Item.SingleClip.RigPair) {
            const asset::AnimationAssetData& Clip = *Item.SingleClip.Clip;
            const f32 IkTime = ResolveClipTime(Clip, Animation.CurrentTimeSec, Animation.Looping);
            SampleMmdIkEnabled(Skeleton.MmdRig, Clip, IkTime, MmdIkEnabledScratch());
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
    } else if (Item.GraphProfile != nullptr) {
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
        // No animation graph loaded: hold the bind pose (the missing profile is reported when resolving clips).
        InitializeBindPose(Skeleton, Run.LocalPoses);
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
                : std::string(core::EnumName(Run.ActiveState));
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
    // Transitions start from the pose before the root follow offset (motion matching samples its clips without it).
    Run.BasePoses = Run.LocalPoses;
    if (Item.HasRootOffset && State.Joints.Hips >= 0) {
        // Motion matching root follow: the whole pose moves to where the clip's own root motion put it.
        ComputeModelAndSkinningMatrices(
            Skeleton,
            Run.LocalPoses,
            Scratch.SourceModelMatrices,
            State.SkinningMatrices,
            Scratch.VisitState
        );
        const f32 Yaw = Item.RootYawOffsetRad;
        const core::Vec3 Offset = Item.RootOffsetModelM;
        // RemoveMotionRoot(root) maps P to R(-root yaw) (P - root position): pick the root that gives R(Yaw) P +
        // Offset.
        const MotionRoot Shift{
            .PositionM = glm::angleAxis(-Yaw, core::Vec3{0.0f, 1.0f, 0.0f}) * -Offset,
            .YawRad = -Yaw,
        };
        RemoveMotionRoot(Skeleton, State.Joints.Hips, Shift, Scratch.SourceModelMatrices, Run.LocalPoses);
        LeadTorsoTowardFacing(Item, Yaw);
    }

    ApplyUpperBodyLayer(Item, SafeDeltaSec);

    // MMD append bones and IK (PMX-converted skeletons only), in the rig's deform order.
    if (!Skeleton.MmdRig.IsEmpty()) {
        SolveMmdRig(Skeleton, MmdIkEnabledScratch(), Run.LocalPoses, MmdWorkerScratch(), &State.MmdStats);
    }

    ApplyLocomotionAdjustments(Item);

    ApplyLookAtAndHandIk(Item);
}

// Advances the animator clock, tracks locomotion state changes (snapshotting the pose the transition starts from) and
// evaluates the pose; a settled ragdoll state only refreshes the matrices.
void EvaluateAnimatorPose(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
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

    // Snapshot the shown pose whenever LocomotionState changes: the transition fades from it (also out of a settled
    // ragdoll into GetUpFront / GetUpBack).
    if (!Run.StateInitialized) {
        Run.ActiveState = Animation.LocomotionState;
        Run.ActiveCustomStateName = (Animation.LocomotionState == LocomotionAnimationState::CustomState)
            ? Animation.CustomStateName
            : std::string{};
        Run.StateLocalTimeSec = 0.0f;
        Run.StateInitialized = true;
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
        Run.StateLocalTimeSec = StartSec;
    } else if (Animation.Playing && DeltaSec > 0.0f) {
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
    AnimationWorkerScratch& Scratch = WorkerScratch();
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
            const f32 Interval = Expression.BlinkIntervalSec;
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

}  // namespace

void EvaluateWorkItemOnWorker(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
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

// An AnimationGraph animator whose profile is not in the animation graph plays the default profile instead, or holds
// the bind pose when no graph is loaded. Reported once per profile name, so a misspelled name does not go unnoticed.
void ReportMissingGraphProfile(
    const AnimationGraphStore& Graphs,
    const AnimatorComponent& Animator,
    world::EntityId Entity,
    EntityAnimationRuntimeState& State
) {
    if (Animator.Mode != AnimationPlaybackMode::AnimationGraph || Graphs.HasProfile(Animator.AnimationGraphProfile)) {
        State.ReportedMissingProfile.clear();
        return;
    }
    if (State.ReportedMissingProfile == Animator.AnimationGraphProfile) {
        return;
    }
    State.ReportedMissingProfile = Animator.AnimationGraphProfile;
    PLANA_LOG_WARN(
        "Animation",
        "Entity {}:{} asks for animation graph profile '{}', which is not loaded; {}",
        Entity.Index,
        Entity.Generation,
        Animator.AnimationGraphProfile,
        Graphs.FindProfile(Animator.AnimationGraphProfile) != nullptr ? "playing the default profile"
                                                                      : "holding the bind pose (no graph loaded)"
    );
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

}  // namespace plana::anim
