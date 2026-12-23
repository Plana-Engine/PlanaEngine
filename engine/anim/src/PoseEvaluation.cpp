#include <array>
#include <format>

#include "AnimationEvaluation.h"
#include "plana/core/EnumNames.h"
#include "plana/core/StringId.h"

namespace plana::anim {

namespace {

[[nodiscard]] f32 TorsoLeadRad(const EvaluationWorkItem& Item, f32 YawLagRad) {
    f32 Ratio = 1.0f;
    f32 MaxRad = Item.Graph != nullptr ? core::ToRadians(Item.Graph->TurnAround.StandingMaxTwistDeg).Value : 0.0f;
    if (const MotionMatchingDescription* Settings = Item.MotionSettings; Settings != nullptr) {
        Ratio = Settings->TorsoLeadRatio;
        MaxRad = glm::radians(Settings->MaxTorsoLeadDeg);
    }
    return std::clamp(-YawLagRad * Ratio, -MaxRad, MaxRad);
}

void LeadTorsoTowardFacing(EvaluationWorkItem& Item, f32 YawLagRad) {
    const f32 TotalRad = TorsoLeadRad(Item, YawLagRad);
    if (TotalRad == 0.0f) {
        return;
    }
    const EntityAnimationCache& State = *Item.State;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    std::vector<JointLocalTransform>& Poses = Item.MeshRun->LocalPoses;
    std::array<i32, 3> Chain{State.Joints.Spine, State.Joints.Chest, State.Joints.UpperChest};
    const std::ptrdiff_t Valid = std::ranges::count_if(Chain, [&](i32 Joint) {
        return Joint >= 0 && std::cmp_less(Joint, Poses.size()) &&
            Skeleton.Joints[static_cast<usize>(Joint)].ParentIndex >= 0;
    });
    if (Valid == 0) {
        return;
    }
    const core::Quat Twist = glm::angleAxis(TotalRad / static_cast<f32>(Valid), core::Axis::Up);
    AnimationWorkerScratch& Scratch = WorkerScratch();
    ComputeModelMatrices(Skeleton, Poses, Scratch.SourceModelMatrices);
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

void BlendStateTransition(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const AnimatorComponent& Animation = *Item.Animator;

    if (Item.PendingClipTransition && !Run.PendingInertialization) {
        AnimationWorkerScratch& Scratch = WorkerScratch();
        StepPoseBack(
            Scratch.TransitionClipNow,
            Scratch.TransitionClipPrevious,
            Item.MeshRun->LocalPoses,
            Scratch.PoseC
        );
        BeginPoseInertialization(
            Scratch.TransitionSource,
            Scratch.TransitionSourcePrevious,
            Item.MeshRun->LocalPoses,
            PlaybackDeltaSec,
            Run.Inertialization,
            Scratch.PoseC
        );
        Run.MotionMatching.OwnsTransition = true;
    }
    Item.PendingClipTransition = false;
    if (Run.PendingInertialization) {
        BeginPoseInertialization(
            Run.FrozenTransitionPose,
            Run.PreviousLocalPoses,
            Item.MeshRun->LocalPoses,
            PlaybackDeltaSec,
            Run.Inertialization
        );
        Run.PreviousLocalPoses = Run.FrozenTransitionPose;
        Run.PendingInertialization = false;
        Run.MotionMatching.OwnsTransition = false;
    }
    f32 HalfLifeSec = Animation.TransitionHalfLifeSec;
    if (Run.TurnAround.OwnsTransition && Item.Graph != nullptr) {
        HalfLifeSec = Item.Graph->TurnAround.BlendHalfLifeSec;
    } else if (Item.StateSettings->EnterHalfLifeSec > 0.0f) {
        HalfLifeSec = Item.StateSettings->EnterHalfLifeSec;
    }
    HalfLifeSec = std::max(0.0f, HalfLifeSec);
    std::vector<f32>& JointHalfLifeSec = WorkerScratch().JointHalfLifeSec;
    JointHalfLifeSec.clear();
    if (Run.Inertialization.Active && !Run.TurnAround.OwnsTransition && Run.MotionMatching.OwnsTransition &&
        Item.MotionSettings != nullptr && Item.MotionSettings->UpperBodyJumpHalfLifeSec > 0.0f) {
        BuildUpperBodyBoneMask(
            *Item.Skeleton,
            Item.State->Avatar.get(),
            Item.UpperLayerSettings->SpineFeatherWeight,
            Item.UpperLayerSettings->ChestFeatherWeight,
            JointHalfLifeSec
        );
        for (f32& Value : JointHalfLifeSec) {
            Value = glm::mix(HalfLifeSec, Item.MotionSettings->UpperBodyJumpHalfLifeSec, Value);
        }
    }
    StepPoseInertialization(Run.Inertialization, JointHalfLifeSec, HalfLifeSec, PlaybackDeltaSec);
    ApplyPoseInertialization(Run.Inertialization, Item.MeshRun->LocalPoses);
}

namespace {

[[nodiscard]] std::optional<RootMotionSpan> SamplePlayerPose(EvaluationWorkItem& Item, f32 PreviousTimeSec) {
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const f32 TimeSec = Item.Carried->CurrentTimeSec;
    const bool Looping = Item.ClipPlayer->Looping;
    if (!Skeleton.MmdRig.IkChains.empty() && Item.PlayerClip.Clip && !Item.PlayerClip.RigPair) {
        const asset::AnimationAssetData& Clip = *Item.PlayerClip.Clip;
        SampleMmdIkEnabled(Skeleton.MmdRig, Clip, ResolveClipTime(Clip, TimeSec, Looping), MmdIkEnabledScratch());
    }
    SampleResolvedClip(
        Skeleton,
        Item.PlayerClip,
        TimeSec,
        Looping,
        Item.MeshRun->LocalPoses,
        WorkerScratch(),
        &Item.State->ClipMorphs
    );
    if (!Item.PlayerClip.Clip) {
        return std::nullopt;
    }
    Item.State->LastActiveClipPath = Item.PlayerClip.Clip->LogicalPath;
    if (!Item.Animator->EnableRootMotion) {
        return std::nullopt;
    }
    return RootMotionSpan{
        .Clip = Item.PlayerClip,
        .PreviousTimeSec = PreviousTimeSec,
        .CurrentTimeSec = TimeSec,
        .Looping = Looping,
    };
}

void FinishActionState(EvaluationWorkItem& Item) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const bool PlaysAction = Item.Graph != nullptr && !Run.ActionStateName.IsEmpty() &&
        Run.ActiveState == LocomotionAnimationState::CustomState && Run.ActiveCustomStateName == Run.ActionStateName;
    if (!PlaysAction || Item.StateSettings->Looping || !Item.ActiveStateClip.Clip) {
        return;
    }
    const f32 DurationSec = Item.ActiveStateClip.Clip->DurationSec;
    if (DurationSec <= 1e-4f || Run.StateLocalTimeSec < DurationSec) {
        return;
    }
    Item.State->LocalNotifies.push_back(
        AnimationNotifyMessage{
            .Source = {},
            .EventName = core::StringId::FromText(std::format("StateFinished:{}", Run.ActionStateName.GetText())),
            .NormalizedPhase = 1.0f,
            .LocomotionSpeedMps = Item.Input->LocomotionSpeedMps,
        }
    );
    Run.ActionStateName = Item.StateSettings->OnFinishState;
}

}  // namespace

void EvaluateAnimatedPose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec, f32 PreviousGlobalTime) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    EntityAnimationCache& State = *Item.State;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    Run.PoseOutput.ClipSpeedMps = 0.0f;
    Run.PoseOutput.ClipDirection = core::Vec2{0.0f, 0.0f};
    Run.PoseOutput.ClipContacts = {false, false};

    State.LastBlendWeights2D.clear();
    State.LastBlendClips2D.clear();
    State.LastActiveClipPath.clear();

    MmdIkEnabledScratch().assign(Skeleton.MmdRig.IkChains.size(), 1u);
    Scratch.SampledRetargetedClip = false;
    std::optional<RootMotionSpan> RootMotion;
    if (Item.ClipPlayer != nullptr) {
        RootMotion = SamplePlayerPose(Item, PreviousGlobalTime);
    } else if (Item.Graph != nullptr) {
        RootMotion = SampleAnimationGraphPose(Item, PlaybackDeltaSec);
        BlendLandPose(Item);
    } else {
        InitializeBindPose(Skeleton, Item.MeshRun->LocalPoses);
    }
    if (RootMotion.has_value()) {
        ExtractRootMotion(Item, *RootMotion, PlaybackDeltaSec);
    }
    if (Item.ClipPlayer == nullptr && PlaybackDeltaSec > 0.0f) {
        FinishActionState(Item);
    }

    BlendStateTransition(Item, PlaybackDeltaSec);
    Run.BasePoses = Item.MeshRun->LocalPoses;
    if (Item.HasRootOffset && State.Joints.Hips >= 0) {
        ComputeModelMatrices(Skeleton, Item.MeshRun->LocalPoses, Scratch.SourceModelMatrices);
        const MotionRoot Offset{.PositionM = Item.RootOffsetModelM, .YawRad = Item.RootYawOffsetRad};
        ApplyMotionRoot(Skeleton, State.Joints.Hips, Offset, Scratch.SourceModelMatrices, Item.MeshRun->LocalPoses);
        LeadTorsoTowardFacing(Item, Item.RootYawOffsetRad);
    }

    ApplyUpperBodyLayer(Item, PlaybackDeltaSec);

    if (!Skeleton.MmdRig.IsEmpty()) {
        if (Scratch.SampledRetargetedClip) {
            MmdIkEnabledScratch().assign(Skeleton.MmdRig.IkChains.size(), 0u);
        }
        SolveMmdRig(Skeleton, MmdIkEnabledScratch(), Item.MeshRun->LocalPoses, MmdWorkerScratch(), &State.MmdStats);
    }
    Run.PoseOutput.UsesClipContacts = Run.TurnAround.Active;
    Run.PoseOutput.PoseJumpCount = Run.MotionMatching.JumpCount + Run.MotionMatching.SourceSwitchCount;
    Run.PoseOutput.CapturedTurnLean = Run.MotionMatching.Active;
}

// A graph plays the clip of a standing character at the animator's own time; its other clips follow other clocks.
const asset::AnimationAssetData* FindLoopOfCurrentTime(const EvaluationWorkItem& Item) {
    if (Item.ClipPlayer != nullptr) {
        return Item.ClipPlayer->Looping ? Item.PlayerClip.Clip.get() : nullptr;
    }
    const auto Standing = std::ranges::find_if(Item.GraphSamples2D, IsStanding);
    return Standing != Item.GraphSamples2D.end() ? Standing->Ref.Clip.get() : nullptr;
}

void AdvanceAnimatorState(EvaluationWorkItem& Item) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const AnimatorComponent& Animation = *Item.Animator;
    const f32 DeltaSec = Item.EffectiveDeltaSec;

    if (!std::isfinite(Run.CurrentTimeSec)) {
        Run.CurrentTimeSec = 0.0f;
    }
    if (!std::isfinite(Run.NormalizedPhase)) {
        Run.NormalizedPhase = 0.0f;
    }
    if (!std::isfinite(Run.UpperBodyTimeSec)) {
        Run.UpperBodyTimeSec = 0.0f;
    }

    const f32 SafeSpeed = std::isfinite(Animation.PlaybackSpeedScale) ? Animation.PlaybackSpeedScale : 1.0f;
    const f32 PlaybackDeltaSec =
        (Animation.Playing && std::isfinite(DeltaSec) && DeltaSec > 0.0f) ? (DeltaSec * SafeSpeed) : 0.0f;
    f32 PreviousGlobalTime = Run.CurrentTimeSec;
    Run.CurrentTimeSec += PlaybackDeltaSec;
    if (const asset::AnimationAssetData* const Loop = FindLoopOfCurrentTime(Item)) {
        const f32 PreciseSec = KeepLoopTimePrecise(Run.CurrentTimeSec, Loop->DurationSec);
        PreviousGlobalTime += PreciseSec - Run.CurrentTimeSec;
        Run.CurrentTimeSec = PreciseSec;
    }

    Run.NormalizedPhase = std::fmod(Run.NormalizedPhase, 1.0f);
    if (Run.NormalizedPhase < 0.0f) {
        Run.NormalizedPhase += 1.0f;
    }

    if (!Run.StateInitialized) {
        Run.ActiveState = Run.TargetState;
        Run.ActiveCustomStateName = Run.TargetCustomStateName;
        Run.StateLocalTimeSec = 0.0f;
        Run.StateInitialized = true;
        Run.ActionRestart = false;
    } else if (
        Run.TargetState != Run.ActiveState || Run.TargetCustomStateName != Run.ActiveCustomStateName ||
        Run.ActionRestart
    ) {
        Run.ActionRestart = false;
        Run.FrozenTransitionPose = TransitionSourcePose(Run, *Item.MeshRun);
        Run.PendingInertialization = !Item.MeshRun->LocalPoses.empty();
        const bool Landed = Run.ActiveState != LocomotionAnimationState::Grounded &&
            Run.TargetState == LocomotionAnimationState::Grounded;
        if (Landed && Run.StateMovingClip >= 0 && Run.PreviousLocalPoses.size() == Skeleton.Joints.size()) {
            MatchPhaseToShownPose(Item, PlaybackDeltaSec);
        }
        Run.LandingTimeSec = Landed && Item.LandClip.Clip ? Item.LandingSettings->LandContactSec : -1.0f;
        Run.LandingMovingClip = Run.StateMovingClip;
        Run.LandingStateKey = GraphStateKey(Run.ActiveState, Run.ActiveCustomStateName);
        const f32 StartSec = StateStartSec(Item);
        Run.StateMovingClip = ChooseMovingStateClip(Item, StartSec, PlaybackDeltaSec);
        Run.ActiveState = Run.TargetState;
        Run.ActiveCustomStateName = Run.TargetCustomStateName;
        Run.StateLocalTimeSec = StartSec;
    } else if (Animation.Playing && DeltaSec > 0.0f) {
        Run.StateLocalTimeSec += PlaybackDeltaSec;
        if (Item.StateSettings->Looping && Item.ActiveStateClip.Clip) {
            Run.StateLocalTimeSec = KeepLoopTimePrecise(Run.StateLocalTimeSec, Item.ActiveStateClip.Clip->DurationSec);
        }
        if (Run.LandingTimeSec >= 0.0f) {
            Run.LandingTimeSec += PlaybackDeltaSec;
        }
    }
    if (Run.StateMovingClip >= 0 && std::cmp_less(Run.StateMovingClip, Item.MovingStateClips.size())) {
        Item.ActiveStateClip = Item.MovingStateClips[static_cast<usize>(Run.StateMovingClip)];
        if (std::cmp_less(Run.StateMovingClip, Item.MovingAirClips.size())) {
            Item.AirStateClip = Item.MovingAirClips[static_cast<usize>(Run.StateMovingClip)];
        }
    }
    if (Run.ActiveState == LocomotionAnimationState::Ragdoll) {
        ResetGroundedMotion(Run);
    }
    UpdateGroundedSource(Item, PlaybackDeltaSec);
    UpdateTurnAround(Item, PlaybackDeltaSec);
    if (PlaybackDeltaSec > 0.0f && !Run.PendingInertialization) {
        Run.PreviousLocalPoses = TransitionSourcePose(Run, *Item.MeshRun);
    }
    Item.PlaybackDeltaSec = PlaybackDeltaSec;
    Item.PreviousGlobalTime = PreviousGlobalTime;
    Item.AnimatedPose = Run.ActiveState != LocomotionAnimationState::Ragdoll;
}

void MakeMatricesCurrent(EvaluationWorkItem& Item) {
    if (Item.HoldRagdollPose || Item.MatricesCurrent) {
        return;
    }
    ComputeModelAndSkinningMatrices(
        *Item.Skeleton,
        Item.MeshRun->LocalPoses,
        Item.MeshRun->ModelSpaceMatrices,
        Item.MeshRun->SkinningMatrices
    );
    Item.MatricesCurrent = true;
}

void StepItemSpringBones(EvaluationWorkItem& Item, bool HoldRagdollPose) {
    EntityAnimationCache& State = *Item.State;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const f32 DeltaSec = Item.EffectiveDeltaSec;

    if (Item.SpringComponent != nullptr && Item.SpringTuning != nullptr) {
        const bool RagdollActive =
            HoldRagdollPose || (Item.Animator != nullptr && Run.ActiveState == LocomotionAnimationState::Ragdoll);
        if (RagdollActive) {
            ResetSpringBoneSimulation(Item.SpringRun->Simulation);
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
                Item.MeshRun->LocalPoses,
                Item.MeshRun->ModelSpaceMatrices,
                Item.MeshRun->SkinningMatrices,
                State.SpringRig,
                Item.SpringRun->Simulation
            );
        }
    }
}

void EvaluateMorphsAndExpressions(EvaluationWorkItem& Item) {
    EntityAnimationCache& State = *Item.State;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const f32 DeltaSec = Item.EffectiveDeltaSec;

    for (const ActiveMorphWeightEntry& ClipMorph : State.ClipMorphs) {
        AccumulateMorphWeight(
            Item.MeshRun->MorphWeights,
            ClipMorph.MeshLogicalPath,
            ClipMorph.MorphTargetName,
            ClipMorph.MorphTargetIndex,
            ClipMorph.Weight
        );
    }

    if (Item.Expression != nullptr) {
        const ExpressionComponent& Expression = *Item.Expression;
        f32 AutoBlinkWeight = 0.0f;
        if (Expression.AutoBlinkEnabled && !Item.ExternalDrive) {
            const f32 Interval = Expression.BlinkIntervalSec;
            const f32 Duration = std::clamp(Expression.BlinkDurationSec, 0.04f, Interval * 0.5f);
            if ((Item.Animator == nullptr || Item.Animator->Playing) && DeltaSec > 0.0f) {
                Run.BlinkTimerSec = std::fmod(Run.BlinkTimerSec + DeltaSec, Interval);
            }
            if (Run.BlinkTimerSec < Duration) {
                const f32 BlinkPhase = Run.BlinkTimerSec / Duration;
                AutoBlinkWeight = std::sin(BlinkPhase * glm::pi<f32>());
            }
        }

        const f32 FinalBlink = std::clamp(std::max(Expression.BlinkWeight, AutoBlinkWeight), 0.0f, 1.0f);
        struct PresetSample {
            asset::ExpressionPresetId Id;
            const char* FallbackMorphName;
            f32 Weight;
        };
        const std::array<PresetSample, 11> PresetInputs = {{
            {.Id = asset::ExpressionPresetId::Happy, .FallbackMorphName = "Happy", .Weight = Expression.HappyWeight},
            {.Id = asset::ExpressionPresetId::Angry, .FallbackMorphName = "Angry", .Weight = Expression.AngryWeight},
            {.Id = asset::ExpressionPresetId::Sad, .FallbackMorphName = "Sad", .Weight = Expression.SadWeight},
            {.Id = asset::ExpressionPresetId::Relaxed,
             .FallbackMorphName = "Relaxed",
             .Weight = Expression.RelaxedWeight},
            {.Id = asset::ExpressionPresetId::Surprised,
             .FallbackMorphName = "Surprised",
             .Weight = Expression.SurprisedWeight},
            {.Id = asset::ExpressionPresetId::Blink, .FallbackMorphName = "Blink", .Weight = FinalBlink},
            {.Id = asset::ExpressionPresetId::Aa, .FallbackMorphName = "Aa", .Weight = Expression.AaWeight},
            {.Id = asset::ExpressionPresetId::Ih, .FallbackMorphName = "Ih", .Weight = Expression.IhWeight},
            {.Id = asset::ExpressionPresetId::Ou, .FallbackMorphName = "Ou", .Weight = Expression.OuWeight},
            {.Id = asset::ExpressionPresetId::Ee, .FallbackMorphName = "Ee", .Weight = Expression.EeWeight},
            {.Id = asset::ExpressionPresetId::Oh, .FallbackMorphName = "Oh", .Weight = Expression.OhWeight},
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
                        Item.MeshRun->MorphWeights,
                        Bind.MeshLogicalPath,
                        Bind.MorphTargetName,
                        Bind.MorphTargetIndex,
                        EffectiveW * Bind.WeightScale
                    );
                }
            } else {
                AccumulateMorphWeight(Item.MeshRun->MorphWeights, {}, Sample.FallbackMorphName, -1, ClampedValue);
            }
        }
    }
}

}  // namespace

void RunStateStage(EvaluationWorkItem& Item) {
    EntityAnimationCache& State = *Item.State;
    AnimatorRuntimeComponent& Run = *Item.Carried;

    State.LocalNotifies.clear();
    Item.MeshRun->PreviousMorphWeights = Item.MeshRun->MorphWeights;
    Item.MeshRun->MorphWeights.clear();
    State.ClipMorphs.clear();
    Item.AnimatedPose = false;
    Item.MatricesCurrent = false;

    Item.HoldRagdollPose =
        Run.RagdollDriven && (Item.Animator == nullptr || Run.TargetState == LocomotionAnimationState::Ragdoll);
    if (!Item.HoldRagdollPose) {
        Run.RagdollDriven = false;
    }
    if (!Item.HoldRagdollPose && Item.Animator != nullptr) {
        AdvanceAnimatorState(Item);
    }
}

void RunPoseStage(EvaluationWorkItem& Item) {
    if (Item.HoldRagdollPose) {
        return;
    }
    if (Item.AnimatedPose) {
        EvaluateAnimatedPose(Item, Item.PlaybackDeltaSec, Item.PreviousGlobalTime);
        return;
    }
    SkinnedMeshRuntimeComponent& Shown = *Item.MeshRun;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    if (Item.Animator == nullptr || Shown.LocalPoses.size() != Skeleton.Joints.size()) {
        InitializeBindPose(Skeleton, Shown.LocalPoses);
    }
    ComputeModelAndSkinningMatrices(Skeleton, Shown.LocalPoses, Shown.ModelSpaceMatrices, Shown.SkinningMatrices);
    Item.MatricesCurrent = true;
}

void RunAdjustStage(EvaluationWorkItem& Item) {
    if (!Item.AnimatedPose) {
        return;
    }
    ApplyLocomotionAdjustments(Item);
    ApplyLookAtAndHandIk(Item);
    Item.MatricesCurrent = true;
}

void RunSpringBoneStage(EvaluationWorkItem& Item) {
    MakeMatricesCurrent(Item);
    StepItemSpringBones(Item, Item.HoldRagdollPose);
}

void RunFinishStage(EvaluationWorkItem& Item) {
    MakeMatricesCurrent(Item);
    EvaluateMorphsAndExpressions(Item);
}

f32 KeepLoopTimePrecise(f32 TimeSec, f32 ClipDurationSec) noexcept {
    constexpr f32 MaxPreciseSec = 3600.0f;
    return std::abs(TimeSec) > MaxPreciseSec && ClipDurationSec > 0.0f ? std::fmod(TimeSec, ClipDurationSec) : TimeSec;
}

void ResetGroundedMotion(AnimatorRuntimeComponent& Run) {
    Run.PendingInertialization = false;
    Run.Inertialization.Active = false;
    ResetLocomotionAdjustment(Run.Locomotion);
    Run.Trajectory = LocomotionTrajectoryState{};
    Run.MotionMatching = MotionMatchingState{};
}

core::StringId GraphStateKey(LocomotionAnimationState State, core::StringId CustomStateName) noexcept {
    if (State == LocomotionAnimationState::CustomState && !CustomStateName.IsEmpty()) {
        return CustomStateName;
    }
    static const std::array<core::StringId, core::EnumValues<LocomotionAnimationState>.size()> PostureKeys = [] {
        std::array<core::StringId, core::EnumValues<LocomotionAnimationState>.size()> Keys{};
        for (const LocomotionAnimationState Posture : core::EnumValues<LocomotionAnimationState>) {
            Keys[static_cast<usize>(Posture)] = core::StringId::FromText(core::EnumName(Posture));
        }
        return Keys;
    }();
    return PostureKeys[static_cast<usize>(State)];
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
