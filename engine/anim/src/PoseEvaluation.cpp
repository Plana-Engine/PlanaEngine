#include <array>
#include <format>
#include <iterator>

#include "AnimationEvaluation.h"
#include "plana/core/EnumNames.h"
#include "plana/core/StringId.h"

namespace plana::anim {

namespace {

void LeadTorsoTowardFacing(EvaluationWorkItem& Item, f32 RootYawOffsetRad) {
    const MotionMatchingDescription* Settings = Item.MotionSettings;
    if (Settings == nullptr || Settings->TorsoLeadRatio <= 0.0f) {
        return;
    }
    const AnimationCacheRuntimeComponent& Cache = *Item.Cache;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    std::vector<JointLocalTransform>& Poses = Item.MeshRun->LocalPoses;
    std::array<i32, 3> Chain{Cache.Joints.Spine, Cache.Joints.Chest, Cache.Joints.UpperChest};
    const std::ptrdiff_t Valid = std::ranges::count_if(Chain, [&](i32 Joint) {
        return IsValidJointIndex(Joint, Poses.size()) && Skeleton.Joints[static_cast<usize>(Joint)].ParentIndex >= 0;
    });
    if (Valid == 0) {
        return;
    }
    const f32 MaxRad = glm::radians(Settings->MaxTorsoLeadDeg);
    const f32 TotalRad = std::clamp(-RootYawOffsetRad * Settings->TorsoLeadRatio, -MaxRad, MaxRad);
    const core::Quat Twist = glm::angleAxis(TotalRad / static_cast<f32>(Valid), core::Axis::Up);
    AnimationWorkerScratch& Scratch = WorkerScratch();
    ComputeModelMatrices(Skeleton, Poses, Scratch.SourceModelMatrices);
    for (const i32 Joint : Chain) {
        if (!IsValidJointIndex(Joint, Poses.size())) {
            continue;
        }
        const i32 Parent = Skeleton.Joints[static_cast<usize>(Joint)].ParentIndex;
        if (Parent < 0) {
            continue;
        }
        const core::Quat ParentRotation = core::NormalizeOrIdentity(
            glm::quat_cast(core::Mat3(Scratch.SourceModelMatrices[static_cast<usize>(Parent)]))
        );
        JointLocalTransform& Local = Poses[static_cast<usize>(Joint)];
        Local.Rotation =
            core::NormalizeOrIdentity(glm::inverse(ParentRotation) * Twist * ParentRotation * Local.Rotation);
    }
}

void BlendStateTransition(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    const AnimatorComponent& Animation = *Item.Animator;

    if (Item.HeldByTools && (Run.MotionMatching.JumpPending || Run.PendingInertialization)) {
        Run.Inertialization.Active = false;
        Run.PreviousBasePoses.clear();
        Run.PendingInertialization = false;
        Run.MotionMatching.JumpPending = false;
    }
    if (JumpsBetweenMotions(Item, PlaybackDeltaSec) && !Run.PendingInertialization) {
        BeginMotionJumpInertialization(Item, PlaybackDeltaSec);
    }
    Run.MotionMatching.JumpPending = false;
    if (Run.PendingInertialization) {
        BeginPoseInertialization(
            Run.FrozenTransitionPose,
            Run.PreviousBasePoses,
            Item.MeshRun->LocalPoses,
            PlaybackDeltaSec,
            Run.Inertialization
        );
        Run.PreviousBasePoses = Run.FrozenTransitionPose;
        Run.PendingInertialization = false;
    }
    f32 HalfLifeSec = Animation.TransitionHalfLifeSec;
    if (Run.TurnAround.StartedLastTransition() && Item.Graph != nullptr) {
        HalfLifeSec = Item.Graph->TurnAround.BlendHalfLifeSec;
    } else if (Item.StateSettings->EnterHalfLifeSec > 0.0f) {
        HalfLifeSec = Item.StateSettings->EnterHalfLifeSec;
    }
    HalfLifeSec = std::max(0.0f, HalfLifeSec);
    std::vector<f32>& JointHalfLifeSec = WorkerScratch().JointHalfLifeSec;
    JointHalfLifeSec.clear();
    if (Run.Inertialization.Active && !Run.TurnAround.StartedLastTransition() && Item.MotionSettings != nullptr &&
        Item.MotionSettings->UpperBodyPoseJumpHalfLifeSec > 0.0f) {
        BuildUpperBodyBoneMask(
            *Item.Skeleton,
            Item.Cache->Avatar.get(),
            Item.UpperLayerSettings->SpineFeatherWeight,
            Item.UpperLayerSettings->ChestFeatherWeight,
            JointHalfLifeSec
        );
        for (f32& Value : JointHalfLifeSec) {
            Value = glm::mix(HalfLifeSec, Item.MotionSettings->UpperBodyPoseJumpHalfLifeSec, Value);
        }
    }
    StepPoseInertialization(Run.Inertialization, JointHalfLifeSec, HalfLifeSec, PlaybackDeltaSec);
    ApplyPoseInertialization(Run.Inertialization, Item.MeshRun->LocalPoses);
}

namespace {

[[nodiscard]] std::optional<RootMotionSpan> SamplePlayerPose(EvaluationWorkItem& Item, f32 PreviousTimeSec) {
    const f32 TimeSec = Item.Run->CurrentTimeSec;
    const bool Looping = Item.ClipPlayer->Looping;
    SampleResolvedClip(
        *Item.Skeleton,
        Item.PlayerClip,
        TimeSec,
        Looping,
        Item.MeshRun->LocalPoses,
        WorkerScratch(),
        &Item.Cache->ClipMorphs
    );
    if (!Item.PlayerClip.Clip) {
        return std::nullopt;
    }
    Item.Cache->LastActiveClipPath = Item.PlayerClip.Clip->LogicalPath;
    if (!Item.ClipPlayer->ExtractRootMotion) {
        return std::nullopt;
    }
    return RootMotionSpan{
        .Clip = Item.PlayerClip,
        .PreviousTimeSec = PreviousTimeSec,
        .CurrentTimeSec = TimeSec,
        .Looping = Looping,
    };
}

struct MmdRigRules {
    std::span<const u8> IkEnabled;
    std::span<const u32> SkippedAppends;
};

// The base pose decides: a clip of the model's own rig has keys that turn IK on and off, and a clip of another rig
// already put the legs where they belong.
[[nodiscard]] MmdRigRules FindMmdRigRules(const EvaluationWorkItem& Item) {
    const asset::MmdRigData& Rig = Item.Skeleton->MmdRig;
    const AnimatorRuntimeComponent& Run = *Item.Run;
    std::vector<u8>& IkEnabled = MmdIkEnabledScratch();
    IkEnabled.assign(Rig.IkChains.size(), 1u);
    bool IsRetargeted = false;
    const auto FollowClip = [&](const ResolvedClipRef& Ref, f32 TimeSec, bool Looping) {
        IsRetargeted = Ref.IsRetargeted();
        if (!IsRetargeted && Ref.Clip) {
            SampleMmdIkEnabled(Rig, *Ref.Clip, ResolveClipTime(*Ref.Clip, TimeSec, Looping), IkEnabled);
        }
    };
    if (Item.ClipPlayer != nullptr) {
        FollowClip(Item.PlayerClip, Run.CurrentTimeSec, Item.ClipPlayer->Looping);
    } else if (Item.Graph != nullptr && PlaysStateClip(Item)) {
        FollowClip(Item.ActiveStateClip, Run.StateLocalTimeSec, Item.StateSettings->Looping);
    } else {
        IsRetargeted =
            std::ranges::any_of(Item.GraphSamples2D, &ResolvedClipRef::IsRetargeted, &EvaluateSampleInput::Ref) ||
            std::ranges::any_of(Item.MotionClips, &ResolvedClipRef::IsRetargeted);
    }
    if (!IsRetargeted) {
        return MmdRigRules{.IkEnabled = IkEnabled};
    }
    IkEnabled.assign(Rig.IkChains.size(), 0u);
    return MmdRigRules{.IkEnabled = IkEnabled, .SkippedAppends = Item.Cache->AppendsAboveHumanoidBones};
}

void FinishActionState(EvaluationWorkItem& Item) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    const bool PlaysAction = Item.Graph != nullptr && !Run.ActionStateName.IsEmpty() &&
        Run.ActiveState == LocomotionAnimationState::CustomState && Run.ActiveCustomStateName == Run.ActionStateName;
    if (!PlaysAction || Item.StateSettings->Looping) {
        return;
    }
    const f32 DurationSec = Item.ActiveStateClip.Clip ? Item.ActiveStateClip.Clip->DurationSec : 0.0f;
    const bool PlayedToEnd = DurationSec > 1e-4f && Run.StateLocalTimeSec >= DurationSec;
    if (!PlayedToEnd && !Item.ActiveStateClip.LoadFailed) {
        return;
    }
    Item.Cache->LocalNotifies.push_back(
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

void EvaluateAnimatedPose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec, f32 PreviousTimeSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    AnimationCacheRuntimeComponent& Cache = *Item.Cache;
    AnimatorRuntimeComponent& Run = *Item.Run;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    Run.PoseOutput.ClipSpeedMps = 0.0f;
    Run.PoseOutput.ClipDirection = core::Vec2{0.0f, 0.0f};
    Run.PoseOutput.ClipContacts = {false, false};

    Cache.LastBlendWeights2D.clear();
    Cache.LastActiveClipPath.clear();

    std::optional<RootMotionSpan> RootMotion;
    if (Item.ClipPlayer != nullptr) {
        RootMotion = SamplePlayerPose(Item, PreviousTimeSec);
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
    if (Item.HasRootOffset && Cache.Joints.Hips >= 0) {
        ComputeModelMatrices(Skeleton, Item.MeshRun->LocalPoses, Scratch.SourceModelMatrices);
        const MotionRoot Offset{.PositionM = Item.RootOffsetModelM, .YawRad = Item.RootYawOffsetRad};
        ApplyMotionRoot(Skeleton, Cache.Joints.Hips, Offset, Scratch.SourceModelMatrices, Item.MeshRun->LocalPoses);
        LeadTorsoTowardFacing(Item, Item.RootYawOffsetRad);
    }

    ApplyUpperBodyLayer(Item, PlaybackDeltaSec);

    if (!Skeleton.MmdRig.IsEmpty()) {
        const MmdRigRules Rules = FindMmdRigRules(Item);
        SolveMmdRig(
            Skeleton,
            Rules.IkEnabled,
            Rules.SkippedAppends,
            Item.MeshRun->LocalPoses,
            MmdWorkerScratch(),
            &Cache.MmdStats
        );
    }
    Run.PoseOutput.UsesClipContacts = Run.TurnAround.Active;
    Run.PoseOutput.PoseJumpCount = Run.MotionMatching.JumpCount + Run.MotionMatching.SourceSwitchCount;
    Run.PoseOutput.PlaysRecordedGait = Run.MotionMatching.Active;
}

namespace {

f32 PlaybackDelta(const AnimatorComponent& Animation, f32 DeltaSec) noexcept {
    return Animation.Playing && DeltaSec > 0.0f ? DeltaSec * Animation.PlaybackSpeedScale : 0.0f;
}

// A graph plays the clip of a standing character at the animator's own time; its other clips follow other clocks.
const asset::AnimationAssetData* FindLoopOfCurrentTime(const EvaluationWorkItem& Item) {
    if (Item.ClipPlayer != nullptr) {
        return Item.ClipPlayer->Looping ? Item.PlayerClip.Clip.get() : nullptr;
    }
    const auto Standing = std::ranges::find_if(Item.GraphSamples2D, IsStanding);
    return Standing != Item.GraphSamples2D.end() ? Standing->Ref.Clip.get() : nullptr;
}

void AdvanceClocks(EvaluationWorkItem& Item) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    Item.PreviousTimeSec = Run.CurrentTimeSec;
    Run.CurrentTimeSec += Item.PlaybackDeltaSec;
    if (const asset::AnimationAssetData* const Loop = FindLoopOfCurrentTime(Item)) {
        const f32 PreciseSec = KeepLoopTimePrecise(Run.CurrentTimeSec, Loop->DurationSec);
        Item.PreviousTimeSec += PreciseSec - Run.CurrentTimeSec;
        Run.CurrentTimeSec = PreciseSec;
    }

    Run.NormalizedPhase = std::fmod(Run.NormalizedPhase, 1.0f);
    if (Run.NormalizedPhase < 0.0f) {
        Run.NormalizedPhase += 1.0f;
    }
}

// A state's time runs from the first step that moves time on. Paused steps before it show the start of the state.
void StartInTargetState(AnimatorRuntimeComponent& Run, bool TimeMoves) {
    Run.ActiveState = Run.TargetState;
    Run.ActiveCustomStateName = Run.TargetCustomStateName;
    Run.StateLocalTimeSec = 0.0f;
    Run.StateInitialized = TimeMoves;
    Run.ActionRestart = false;
}

void SwitchToTargetState(EvaluationWorkItem& Item) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    Run.ActionRestart = false;
    Run.FrozenTransitionPose = LastBasePose(Run, *Item.MeshRun);
    Run.PendingInertialization = !Item.MeshRun->LocalPoses.empty();
    const bool Landed =
        Run.ActiveState != LocomotionAnimationState::Grounded && Run.TargetState == LocomotionAnimationState::Grounded;
    if (Landed && Run.StateMovingClip >= 0 && Run.PreviousBasePoses.size() == Item.Skeleton->Joints.size()) {
        MatchPhaseToShownPose(Item, Item.PlaybackDeltaSec);
    }
    Run.LandingTimeSec = Landed && Item.LandClip.Clip ? Item.LandingStateSettings->LandContactSec : -1.0f;
    Run.LandingMovingClip = Run.StateMovingClip;
    Run.LandingStateKey = GraphStateKey(Run.ActiveState, Run.ActiveCustomStateName);
    const f32 StartSec = StateStartSec(Item);
    Run.StateMovingClip = ChooseMovingStateClip(Item, StartSec, Item.PlaybackDeltaSec);
    Run.ActiveState = Run.TargetState;
    Run.ActiveCustomStateName = Run.TargetCustomStateName;
    Run.StateLocalTimeSec = StartSec;
}

void UseMovingStateClips(EvaluationWorkItem& Item) {
    const i32 MovingClip = Item.Run->StateMovingClip;
    if (MovingClip < 0 || !std::cmp_less(MovingClip, Item.MovingStateClips.size())) {
        return;
    }
    Item.ActiveStateClip = Item.MovingStateClips[static_cast<usize>(MovingClip)];
    if (std::cmp_less(MovingClip, Item.MovingAirClips.size())) {
        Item.AirStateClip = Item.MovingAirClips[static_cast<usize>(MovingClip)];
    }
}

}  // namespace

void AdvanceAnimatorState(EvaluationWorkItem& Item) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    const f32 PlaybackDeltaSec = PlaybackDelta(*Item.Animator, Item.SinceLastEvaluationSec);
    Item.PlaybackDeltaSec = PlaybackDeltaSec;
    AdvanceClocks(Item);

    if (!Run.StateInitialized) {
        StartInTargetState(Run, Item.SinceLastEvaluationSec > 0.0f);
    } else if (
        Run.TargetState != Run.ActiveState || Run.TargetCustomStateName != Run.ActiveCustomStateName ||
        Run.ActionRestart
    ) {
        SwitchToTargetState(Item);
    } else {
        Run.StateLocalTimeSec += PlaybackDeltaSec;
        if (Item.StateSettings->Looping && Item.ActiveStateClip.Clip) {
            Run.StateLocalTimeSec = KeepLoopTimePrecise(Run.StateLocalTimeSec, Item.ActiveStateClip.Clip->DurationSec);
        }
        if (Run.LandingTimeSec >= 0.0f) {
            Run.LandingTimeSec += PlaybackDeltaSec;
        }
    }
    UseMovingStateClips(Item);
    // A body moved by physics or by a timeline shows that pose alone: nothing of the walk before it blends in.
    if (Run.ActiveState == LocomotionAnimationState::Ragdoll || Item.ExternalDrive) {
        ResetGroundedMotion(Run);
    }
    UpdateSteadyGaitBlend(Item, PlaybackDeltaSec);
    UpdateTurnAround(Item, PlaybackDeltaSec);
    if (PlaybackDeltaSec > 0.0f && !Run.PendingInertialization && !LandClipStartsToFade(Item)) {
        Run.PreviousBasePoses = LastBasePose(Run, *Item.MeshRun);
    }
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
        Item.MeshRun->SkinningMatrices.Edit()
    );
    Item.MatricesCurrent = true;
}

void StepItemSpringBones(EvaluationWorkItem& Item, bool HoldRagdollPose) {
    AnimationCacheRuntimeComponent& Cache = *Item.Cache;
    AnimatorRuntimeComponent& Run = *Item.Run;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const f32 DeltaSec = Item.SinceLastEvaluationSec;

    if (Item.SpringComponent != nullptr && Item.SpringTuning != nullptr) {
        const bool RagdollActive =
            HoldRagdollPose || (Item.Animator != nullptr && Run.ActiveState == LocomotionAnimationState::Ragdoll);
        if (RagdollActive) {
            ResetSpringBoneSimulation(Item.SpringRun->Simulation);
        } else {
            const SpringBoneComponent& Spring = *Item.SpringComponent;
            StepSpringBones(
                Skeleton,
                *Item.SpringTuning,
                SpringBoneStepInput{
                    .DeltaSec = DeltaSec,
                    .TickSec = Item.SpringTickSec,
                    .SimTimeSec = Item.SpringSimTimeSec,
                    .EntityWorldPosition = Item.EntityWorldPosition,
                    .EntityWorldRotation = Item.EntityWorldRotation,
                    .EntityUniformScale = Item.EntityWorldScale.y,
                    .WindScale = Spring.WindScale,
                    .HeadwindStrength = Spring.HeadwindStrength,
                    .StiffnessScale = std::max(0.0f, Spring.StiffnessScale),
                    .GravityScale = Spring.GravityScale,
                    .DragScale = std::max(0.0f, Spring.DragScale),
                    .AnchorInertiaScale = std::max(0.0f, Spring.AnchorInertiaScale),
                },
                Item.MeshRun->LocalPoses,
                Item.MeshRun->ModelSpaceMatrices,
                Item.MeshRun->SkinningMatrices.Edit(),
                Cache.SpringRig,
                Item.SpringRun->Simulation
            );
        }
    }
}

// The weight of the blink that runs by itself, 0 between blinks.
f32 StepAutoBlink(const EvaluationWorkItem& Item, const ExpressionComponent& Expression) {
    if (!Expression.AutoBlinkEnabled || Item.ExternalDrive) {
        return 0.0f;
    }
    f32& TimerSec = Item.Run->BlinkTimerSec;
    const f32 IntervalSec = Expression.BlinkIntervalSec;
    const f32 DurationSec = std::clamp(Expression.BlinkDurationSec, 0.04f, IntervalSec * 0.5f);
    if ((Item.Animator == nullptr || Item.Animator->Playing) && Item.SinceLastEvaluationSec > 0.0f) {
        TimerSec = std::fmod(TimerSec + Item.SinceLastEvaluationSec, IntervalSec);
    }
    return TimerSec < DurationSec ? std::sin(TimerSec / DurationSec * glm::pi<f32>()) : 0.0f;
}

// An avatar without this preset uses the morph target of the same name on every mesh.
void AddExpressionPreset(
    EvaluationWorkItem& Item,
    asset::ExpressionPresetId Preset,
    std::string_view Name,
    f32 Wanted
) {
    if (Wanted <= 1e-4f) {
        return;
    }
    const f32 Weight = std::min(Wanted, 1.0f);
    std::vector<ActiveMorphWeightEntry>& Morphs = Item.MeshRun->MorphWeights;
    const asset::HumanoidAvatarPtr& Avatar = Item.Cache->Avatar;
    const asset::ExpressionBindingDescription* Binding = Avatar ? Avatar->FindExpressionPreset(Preset) : nullptr;
    if (Binding == nullptr || Binding->MorphBinds.empty()) {
        AccumulateMorphWeight(Morphs, {}, Name, -1, Weight);
        return;
    }
    if (Binding->IsBinary && Weight < 0.5f) {
        return;
    }
    const f32 BoundWeight = Binding->IsBinary ? 1.0f : Weight;
    for (const asset::MorphTargetBindDescription& Bind : Binding->MorphBinds) {
        const f32 BindWeight = BoundWeight * Bind.WeightScale;
        AccumulateMorphWeight(Morphs, Bind.MeshLogicalPath, Bind.MorphTargetName, Bind.MorphTargetIndex, BindWeight);
    }
}

void EvaluateMorphsAndExpressions(EvaluationWorkItem& Item) {
    for (const ActiveMorphWeightEntry& ClipMorph : Item.Cache->ClipMorphs) {
        AccumulateMorphWeight(
            Item.MeshRun->MorphWeights,
            ClipMorph.MeshLogicalPath,
            ClipMorph.MorphTargetName,
            ClipMorph.MorphTargetIndex,
            ClipMorph.Weight
        );
    }
    if (Item.Expression == nullptr) {
        return;
    }
    using enum asset::ExpressionPresetId;
    const ExpressionComponent& Expression = *Item.Expression;
    const f32 BlinkWeight = std::max(Expression.BlinkWeight, StepAutoBlink(Item, Expression));
    AddExpressionPreset(Item, Happy, "Happy", Expression.HappyWeight);
    AddExpressionPreset(Item, Angry, "Angry", Expression.AngryWeight);
    AddExpressionPreset(Item, Sad, "Sad", Expression.SadWeight);
    AddExpressionPreset(Item, Relaxed, "Relaxed", Expression.RelaxedWeight);
    AddExpressionPreset(Item, Surprised, "Surprised", Expression.SurprisedWeight);
    AddExpressionPreset(Item, Blink, "Blink", BlinkWeight);
    AddExpressionPreset(Item, Aa, "Aa", Expression.AaWeight);
    AddExpressionPreset(Item, Ih, "Ih", Expression.IhWeight);
    AddExpressionPreset(Item, Ou, "Ou", Expression.OuWeight);
    AddExpressionPreset(Item, Ee, "Ee", Expression.EeWeight);
    AddExpressionPreset(Item, Oh, "Oh", Expression.OhWeight);
}

}  // namespace

namespace {

// What the body did before a teleport must not be read as motion to the new place, however near it is.
void ForgetMotionBeforeTeleport(EvaluationWorkItem& Item) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    if (Run.TeleportSerial == Item.EntityTeleportSerial) {
        return;
    }
    Run.TeleportSerial = Item.EntityTeleportSerial;
    ResetLocomotionAdjustment(Run.Locomotion);
    Run.Trajectory = LocomotionTrajectoryState{};
    Run.MotionMatching.Active = false;
    Run.MotionMatching.History = MotionRootHistory{};
    Run.MotionMatching.HasRootFollow = false;
    Run.MotionMatching.LeftoverMps = core::Vec2{0.0f, 0.0f};
    Run.MotionMatching.TravelMps = core::Vec2{0.0f, 0.0f};
    Run.MotionMatching.Commitment.reset();
    if (Item.SpringRun != nullptr) {
        ResetSpringBoneSimulation(Item.SpringRun->Simulation);
    }
}

}  // namespace

void RunStateStage(EvaluationWorkItem& Item) {
    ForgetMotionBeforeTeleport(Item);
    AnimationCacheRuntimeComponent& Cache = *Item.Cache;
    AnimatorRuntimeComponent& Run = *Item.Run;

    Cache.LocalNotifies.clear();
    Item.MeshRun->PreviousMorphWeights = Item.MeshRun->MorphWeights;
    Item.MeshRun->MorphWeights.clear();
    Cache.ClipMorphs.clear();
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
        EvaluateAnimatedPose(Item, Item.PlaybackDeltaSec, Item.PreviousTimeSec);
        return;
    }
    SkinnedMeshRuntimeComponent& Shown = *Item.MeshRun;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    if (Item.Animator == nullptr || Shown.LocalPoses.size() != Skeleton.Joints.size()) {
        InitializeBindPose(Skeleton, Shown.LocalPoses);
    }
    ComputeModelAndSkinningMatrices(
        Skeleton,
        Shown.LocalPoses,
        Shown.ModelSpaceMatrices,
        Shown.SkinningMatrices.Edit()
    );
    Item.MatricesCurrent = true;
}

void RunAdjustStage(EvaluationWorkItem& Item) {
    if (!Item.AnimatedPose) {
        return;
    }
    ApplyLocomotionAdjustments(Item);
    ApplyLookAtAndHandIk(Item);
    ComputeSkinningMatrices(*Item.Skeleton, Item.MeshRun->ModelSpaceMatrices, Item.MeshRun->SkinningMatrices.Edit());
    Item.MatricesCurrent = true;
}

void RunSpringBoneStage(EvaluationWorkItem& Item) {
    MakeMatricesCurrent(Item);
    StepItemSpringBones(Item, Item.HoldRagdollPose);
}

namespace {

// The one place that catches a NaN or infinity of the animation. What the entity carries to the next tick may hold it
// too, so its animation starts over.
void ReplaceBrokenPose(EvaluationWorkItem& Item) {
    SkinnedMeshRuntimeComponent& Shown = *Item.MeshRun;
    const auto Broken = std::ranges::find_if(Shown.ModelSpaceMatrices, [](const core::Mat4& Matrix) {
        return !core::IsFiniteVec3(core::Vec3{Matrix[0]}) || !core::IsFiniteVec3(core::Vec3{Matrix[1]}) ||
            !core::IsFiniteVec3(core::Vec3{Matrix[2]}) || !core::IsFiniteVec3(core::Vec3{Matrix[3]});
    });
    if (Broken == Shown.ModelSpaceMatrices.end()) {
        return;
    }
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    if (!std::exchange(Item.Cache->ReportedBrokenPose, true)) {
        PLANA_LOG_ERROR(
            "Entity {} shows the rest pose: joint '{}' of '{}' got a pose that is not finite",
            Item.Entity.Index,
            Skeleton.Joints[static_cast<usize>(std::distance(Shown.ModelSpaceMatrices.begin(), Broken))].Name,
            Skeleton.LogicalPath
        );
    }
    *Item.Run = MakeAnimatorRuntime(Item.Animator);
    if (Item.SpringRun != nullptr) {
        ResetSpringBoneSimulation(Item.SpringRun->Simulation);
    }
    InitializeBindPose(Skeleton, Shown.LocalPoses);
    ComputeModelAndSkinningMatrices(
        Skeleton,
        Shown.LocalPoses,
        Shown.ModelSpaceMatrices,
        Shown.SkinningMatrices.Edit()
    );
}

}  // namespace

void RunFinishStage(EvaluationWorkItem& Item) {
    MakeMatricesCurrent(Item);
    ReplaceBrokenPose(Item);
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

namespace {

void MeasureLeg(const asset::SkeletonAssetData& Skeleton, CachedHumanoidJoints& Out) {
    const std::optional<f32> LegLengthM = MeasureLegLength(Skeleton, Out.LeftThigh, Out.LeftCalf, Out.LeftFoot);
    if (!LegLengthM) {
        return;
    }
    Out.LegLengthM = *LegLengthM;
    Out.AnkleHeightM = BindModelPosition(Skeleton, static_cast<usize>(Out.LeftFoot)).y;
    if (IsValidJointIndex(Out.LeftToes, Skeleton.Joints.size())) {
        Out.BallHeightM = BindModelPosition(Skeleton, static_cast<usize>(Out.LeftToes)).y;
    }
}

}  // namespace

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
    MeasureLeg(Skeleton, Out);
}

}  // namespace plana::anim
