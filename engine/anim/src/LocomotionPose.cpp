#include <numbers>

#include "AnimationEvaluation.h"

namespace plana::anim {

namespace {

constexpr f32 ClipProbeRateHz = 60.0f;

void SampleMotionMatchingClip(
    const EvaluationWorkItem& Item,
    usize ClipIndex,
    f32 TimeSec,
    std::vector<JointLocalTransform>& OutPose,
    AnimationWorkerScratch& Scratch
) {
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const usize Source = Item.MotionDatabasePtr->Clips[ClipIndex].SourceIndex;
    SampleResolvedClip(Skeleton, Item.MotionClips[Source], TimeSec, false, OutPose, Scratch, nullptr);
    const i32 Hips = Item.Cache->Joints.Hips;
    if (!IsValidJointIndex(Hips, OutPose.size())) {
        return;
    }
    ComputeModelMatrices(Skeleton, OutPose, Scratch.SourceModelMatrices);
    const MotionRoot Root = SampleMotionRoot(*Item.MotionDatabasePtr, static_cast<u32>(Source), TimeSec);
    RemoveMotionRoot(Skeleton, Hips, Root, Scratch.SourceModelMatrices, OutPose);
}

MotionTrajectoryQuery PredictEntityTrajectory(EvaluationWorkItem& Item) {
    const f32 DeltaSec = Item.SinceLastEvaluationSec;
    LocomotionTrajectoryState& Motion = Item.Run->Trajectory;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const core::Vec2 Velocity = Item.Input->LocalMoveVelocityXzMps;
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    const f32 YawRad = core::YawRadOf(Forward);
    core::Vec2 Acceleration{0.0f, 0.0f};
    if (Motion.HasPrevious && DeltaSec > 1e-5f) {
        Acceleration = (Velocity - Motion.PreviousVelocityMps) / DeltaSec;
        const f32 MeasuredRate = core::WrapSignedRad(YawRad - Motion.PreviousYawRad) / DeltaSec;
        Motion.YawRateRadPerSec += (MeasuredRate - Motion.YawRateRadPerSec) * std::min(1.0f, DeltaSec * 20.0f);
    }
    if (DeltaSec > 0.0f || !Motion.HasPrevious) {
        Motion.PreviousVelocityMps = Velocity;
        Motion.PreviousYawRad = YawRad;
        Motion.HasPrevious = true;
    }
    core::Vec2 Goal = Velocity + Acceleration * Settings.AccelerationLookaheadSec;
    const core::Vec2 Intent = Item.Input->LocalMoveInput;
    const f32 IntentLength = glm::length(Intent);
    if (Settings.PredictFromIntent && IntentLength > 0.1f) {
        Goal = Intent / IntentLength * std::max(glm::length(Velocity), glm::length(Goal));
    } else if (Settings.PredictFromIntent) {
        Goal = core::Vec2{0.0f, 0.0f};
    }
    const core::GroundMoveLimits& Limits = Item.Input->LocalMoveLimits;
    if (Settings.PredictFromIntent && Limits.AccelerationMps2 > 0.0f) {
        return PredictGroundTrajectory(
            Velocity,
            Intent,
            Item.Input->LocalFacingYawRad,
            Item.Input->AskedSpeedMps,
            Limits
        );
    }
    MotionTrajectoryQuery Query = PredictMotionTrajectory(
        Velocity,
        Goal,
        Settings.VelocityHalfLifeSec,
        Motion.YawRateRadPerSec,
        Settings.TurnHalfLifeSec
    );
    return Query;
}

void EmitMotionMatchingFootsteps(
    EvaluationWorkItem& Item,
    std::span<const core::Mat4> ModelMatrices,
    f32 PlaybackDeltaSec
) {
    MotionMatchingState& Motion = Item.Run->MotionMatching;
    const f32 SwitchMarginM = Item.MotionSettings->FootstepMarginM;
    const std::array<i32, 2> Feet{Item.Cache->Joints.LeftFoot, Item.Cache->Joints.RightFoot};
    if (!IsValidJointIndex(Feet[0], ModelMatrices.size()) || !IsValidJointIndex(Feet[1], ModelMatrices.size())) {
        return;
    }
    const f32 LeftHeightM = ModelMatrices[static_cast<usize>(Feet[0])][3].y;
    const f32 RightHeightM = ModelMatrices[static_cast<usize>(Feet[1])][3].y;
    i32 Lower = Motion.LowerFoot;
    if (Lower < 0) {
        Motion.LowerFoot = LeftHeightM <= RightHeightM ? 0 : 1;
        return;
    }
    if (Lower == 0 && RightHeightM < LeftHeightM - SwitchMarginM) {
        Lower = 1;
    } else if (Lower == 1 && LeftHeightM < RightHeightM - SwitchMarginM) {
        Lower = 0;
    }
    if (Lower == Motion.LowerFoot) {
        return;
    }
    Motion.LowerFoot = Lower;
    if (PlaybackDeltaSec <= 0.0f || Item.Graph == nullptr) {
        return;
    }
    const AnimationNotifyFoot Foot = Lower == 0 ? AnimationNotifyFoot::Left : AnimationNotifyFoot::Right;
    const f32 SpeedMps = glm::length(Item.Input->LocalMoveVelocityXzMps);
    for (const AnimationNotifyTriggerDescription& Notify : Item.Graph->LocomotionNotifies) {
        if (Notify.Foot == Foot && SpeedMps >= Notify.MinSpeedMps) {
            Item.Cache->LocalNotifies.push_back(
                AnimationNotifyMessage{
                    .Source = {},
                    .EventName = Notify.EventName,
                    .NormalizedPhase = Notify.NormalizedPhase,
                    .LocomotionSpeedMps = SpeedMps,
                }
            );
        }
    }
}

core::Vec2 ClipTravelShown(const MotionRoot& From, const MotionRoot& To, f32 ShownYawRad, f32 StrideScale) {
    const core::Vec3 Travel =
        glm::angleAxis(ShownYawRad - From.YawRad, core::Axis::Up) * (To.PositionM - From.PositionM) * StrideScale;
    return core::Vec2{Travel.x, Travel.z};
}

struct ClipStep {
    f32 FromSec = 0.0f;
    f32 ToSec = 0.0f;
};

// The part of the clip that one tick plays. At the very start of a clip it is the tick after.
[[nodiscard]] ClipStep ClipStepEndingAt(f32 ClipTimeSec, f32 StepSec) noexcept {
    const f32 FromSec = std::max(0.0f, ClipTimeSec - StepSec);
    return {.FromSec = FromSec, .ToSec = FromSec + StepSec};
}

[[nodiscard]] core::DVec2 GroundOf(const core::WorldPosition64& Position) noexcept {
    return core::DVec2{Position.X, Position.Z};
}

void UpdateMotionRootFollow(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    MotionMatchingState& Motion = Item.Run->MotionMatching;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    const f32 EntityYawRad = core::YawRadOf(Forward);
    const core::DVec2 EntityPositionM = GroundOf(Item.PositionOnGround);
    const core::Vec2 MovedM{EntityPositionM - Motion.PreviousEntityPositionM};
    if (Settings.RootFollowHalfLifeSec <= 0.0f || Motion.ClipIndex < 0) {
        Motion.HasRootFollow = false;
        return;
    }
    if (!Motion.HasRootFollow) {
        Motion.HasRootFollow = true;
        Motion.RootOffsetM = core::Vec2{0.0f, 0.0f};
        Motion.RootYawOffsetRad = 0.0f;
    } else if (PlaybackDeltaSec > 0.0f) {
        const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
        const ClipStep Played = ClipStepEndingAt(Motion.ClipTimeSec, PlaybackDeltaSec * Playing.Variant.PlaybackScale);
        const MotionRoot From = SampleMotionRoot(Database, Playing.SourceIndex, Played.FromSec);
        const MotionRoot To = SampleMotionRoot(Database, Playing.SourceIndex, Played.ToSec);
        const core::Vec2 Step = ClipTravelShown(
            From,
            To,
            Motion.PreviousEntityYawRad + Motion.RootYawOffsetRad,
            Playing.Variant.StrideScale()
        );
        Motion.RootOffsetM += Step - MovedM;
        Motion.RootYawOffsetRad = core::WrapSignedRad(
            Motion.RootYawOffsetRad + core::WrapSignedRad(To.YawRad - From.YawRad) -
            core::WrapSignedRad(EntityYawRad - Motion.PreviousEntityYawRad)
        );
        const core::Vec2 Pull =
            Motion.RootOffsetM * (1.0f - std::exp2(-PlaybackDeltaSec / Settings.RootFollowHalfLifeSec));
        f32 YawPull = Motion.RootYawOffsetRad *
            (1.0f - std::exp2(-PlaybackDeltaSec / std::max(1e-3f, Settings.RootYawFollowHalfLifeSec)));
        core::Vec2 LimitedPull = Pull;
        if (Settings.RootPullRatio > 0.0f) {
            constexpr f32 StandingTravelM = 1e-5f;
            const bool CapsuleMoves = glm::length(MovedM) > StandingTravelM;
            const f32 MaxPullM = Settings.RootPullRatio * glm::length(Step) +
                (CapsuleMoves ? Settings.IdlePullSpeedMps * PlaybackDeltaSec : 0.0f);
            const f32 PullLength = glm::length(Pull);
            if (PullLength > MaxPullM && PullLength > 1e-7f) {
                LimitedPull = Pull * (MaxPullM / PullLength);
            }
            const f32 MaxYawPullRad = Settings.RootPullRatio * std::abs(core::WrapSignedRad(To.YawRad - From.YawRad)) +
                glm::radians(Settings.IdleYawPullDegPerSec) * PlaybackDeltaSec;
            YawPull = std::clamp(YawPull, -MaxYawPullRad, MaxYawPullRad);
        }
        Motion.RootOffsetM -= LimitedPull;
        Motion.RootYawOffsetRad -= YawPull;
        const f32 Length = glm::length(Motion.RootOffsetM);
        if (Length > Settings.MaxRootOffsetM && Length > 1e-6f) {
            Motion.RootOffsetM *= Settings.MaxRootOffsetM / Length;
        }
        const f32 MaxYawRad = glm::radians(Settings.MaxRootYawOffsetDeg);
        Motion.RootYawOffsetRad = std::clamp(Motion.RootYawOffsetRad, -MaxYawRad, MaxYawRad);
    }
    Motion.PreviousEntityPositionM = EntityPositionM;
    Motion.PreviousEntityYawRad = EntityYawRad;
    Item.HasRootOffset = true;
    Item.RootOffsetModelM =
        glm::inverse(Item.EntityWorldRotation) * core::Vec3{Motion.RootOffsetM.x, 0.0f, Motion.RootOffsetM.y};
    Item.RootYawOffsetRad = Motion.RootYawOffsetRad;
}

void FadeMotionRootOffset(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    constexpr f32 OnCapsule = 1e-3f;
    MotionMatchingState& Motion = Item.Run->MotionMatching;
    if (!Motion.HasRootFollow || Item.MotionSettings == nullptr) {
        return;
    }
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    Motion.RootOffsetM *= std::exp2(-PlaybackDeltaSec / std::max(1e-3f, Settings.RootFollowHalfLifeSec));
    Motion.RootYawOffsetRad *= std::exp2(-PlaybackDeltaSec / std::max(1e-3f, Settings.RootYawFollowHalfLifeSec));
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    Motion.PreviousEntityPositionM = GroundOf(Item.PositionOnGround);
    Motion.PreviousEntityYawRad = core::YawRadOf(Forward);
    if (glm::length(Motion.RootOffsetM) < OnCapsule && std::abs(Motion.RootYawOffsetRad) < OnCapsule) {
        Motion.HasRootFollow = false;
        return;
    }
    Item.HasRootOffset = true;
    Item.RootOffsetModelM =
        glm::inverse(Item.EntityWorldRotation) * core::Vec3{Motion.RootOffsetM.x, 0.0f, Motion.RootOffsetM.y};
    Item.RootYawOffsetRad = Motion.RootYawOffsetRad;
}

void RecordDebugPaths(EvaluationWorkItem& Item) {
    MotionMatchingState& Motion = Item.Run->MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    const core::DVec2 CapsuleM = GroundOf(Item.EntityWorldPosition);
    const MotionTrajectoryQuery& Predicted = Item.Run->Trajectory.Path;
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        const core::Vec3 World =
            Item.EntityWorldRotation * core::Vec3{Predicted.PositionsM[Point].x, 0.0f, Predicted.PositionsM[Point].y};
        Motion.PredictedPathWorldM[Point] = CapsuleM + core::DVec2{World.x, World.z};
    }
    const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
    const core::DVec2 ShownM = Motion.HasRootFollow ? CapsuleM + core::DVec2{Motion.RootOffsetM} : CapsuleM;
    const f32 ShownYawRad = core::YawRadOf(Item.EntityWorldRotation * core::Axis::Forward) +
        (Motion.HasRootFollow ? Motion.RootYawOffsetRad : 0.0f);
    const MotionRoot From = SampleMotionRoot(Database, Playing.SourceIndex, Motion.ClipTimeSec);
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        const f32 AheadSec = MotionTrajectoryTimesSec[Point] * Playing.Variant.PlaybackScale;
        const MotionRoot To = SampleMotionRoot(Database, Playing.SourceIndex, Motion.ClipTimeSec + AheadSec);
        Motion.PlayingPathWorldM[Point] =
            ShownM + core::DVec2{ClipTravelShown(From, To, ShownYawRad, Playing.Variant.StrideScale())};
    }
}

void RecordShownRoot(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    MotionMatchingState& Motion = Item.Run->MotionMatching;
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    core::DVec2 PositionM = GroundOf(Item.PositionOnGround);
    f32 YawRad = core::YawRadOf(Forward);
    if (Motion.HasRootFollow) {
        PositionM += core::DVec2{Motion.RootOffsetM};
        YawRad += Motion.RootYawOffsetRad;
    }
    RecordMotionRootHistory(Motion.History, PositionM, YawRad, PlaybackDeltaSec);
}

void RebaseTrajectoryToShownRoot(const EvaluationWorkItem& Item, MotionTrajectoryQuery& Trajectory) {
    const MotionMatchingState& Motion = Item.Run->MotionMatching;
    if (!Motion.HasRootFollow || Item.MotionSettings->RootFollowHalfLifeSec <= 0.0f) {
        return;
    }
    const f32 Moving = std::clamp(
        glm::length(Trajectory.PositionsM.back()) / std::max(1e-3f, Item.MotionSettings->RestingTravelM),
        0.0f,
        1.0f
    );
    const core::Vec3 Offset =
        glm::inverse(Item.EntityWorldRotation) * core::Vec3{Motion.RootOffsetM.x, 0.0f, Motion.RootOffsetM.y} * Moving;
    const core::Quat UndoYaw = glm::angleAxis(-Motion.RootYawOffsetRad * Moving, core::Axis::Up);
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        const core::Vec3 Position =
            UndoYaw * (core::Vec3{Trajectory.PositionsM[Point].x, 0.0f, Trajectory.PositionsM[Point].y} - Offset);
        const core::Vec3 Direction =
            UndoYaw * core::Vec3{Trajectory.Directions[Point].x, 0.0f, Trajectory.Directions[Point].y};
        Trajectory.PositionsM[Point] = core::Vec2{Position.x, Position.z};
        Trajectory.Directions[Point] = core::Vec2{Direction.x, Direction.z};
    }
}

[[nodiscard]] MotionGoal FindMotionGoal(const LocomotionInputRuntimeComponent& Input) {
    const bool Moves = glm::length(Input.LocalMoveInput) > 0.1f;
    const f32 TravelRad = Moves ? core::YawRadOfXz(Input.LocalMoveInput) : 0.0f;
    const f32 SpeedMps = Moves ? Input.AskedSpeedMps : 0.0f;
    if (Input.LocalFacingYawRad.has_value()) {
        return {.TurnRad = Input.LocalFacingYawRad->Value, .TravelRad = TravelRad, .SpeedMps = SpeedMps};
    }
    return {.TurnRad = TravelRad, .SpeedMps = SpeedMps};
}

// The turn to add so that the clip faces the goal at the time it gets there.
f32 SteerTowardGoal(const EvaluationWorkItem& Item, const MotionGoal& Goal, f32 ClipYawRad, f32 PlaybackDeltaSec) {
    const MotionMatchingState& Motion = Item.Run->MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const f32 ArriveAtClipSec = Motion.Commitment.has_value() ? Motion.Commitment->ArriveAtClipSec : 0.0f;
    const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
    const f32 AheadSec =
        std::max(Settings.MinSteerSec, (ArriveAtClipSec - Motion.ClipTimeSec) / Playing.Variant.PlaybackScale);
    const MotionRoot Later =
        SampleMotionRoot(Database, Playing.SourceIndex, Motion.ClipTimeSec + AheadSec * Playing.Variant.PlaybackScale);
    const f32 LeftRad = core::WrapSignedRad(Goal.TurnRad - (Later.YawRad - ClipYawRad));
    const f32 MaxRateRadPerSec = glm::radians(Settings.SteerDegPerSec);
    return std::clamp(LeftRad / AheadSec, -MaxRateRadPerSec, MaxRateRadPerSec) * PlaybackDeltaSec;
}

void MoveCapsuleWithClip(
    EvaluationWorkItem& Item,
    const MotionRoot& From,
    const MotionRoot& To,
    f32 PlaybackDeltaSec,
    bool Jumped
) {
    MotionMatchingState& Motion = Item.Run->MotionMatching;
    const MotionPlaybackVariant& Variant = Item.MotionDatabasePtr->Clips[static_cast<usize>(Motion.ClipIndex)].Variant;
    const MotionGoal Goal = FindMotionGoal(*Item.Input);
    core::Vec2 TravelM = ClipTravelShown(From, To, 0.0f, Variant.StrideScale());
    f32 TurnRad = core::WrapSignedRad(To.YawRad - From.YawRad);
    if (Goal.SpeedMps <= 0.0f && Goal.TravelRad.has_value()) {
        // A body that stands turns only while its clip steps round.
        const f32 MaxExtraRad = Item.MotionSettings->StandingSteerRatio * std::abs(TurnRad);
        TurnRad += std::clamp(SteerTowardGoal(Item, Goal, To.YawRad, PlaybackDeltaSec), -MaxExtraRad, MaxExtraRad);
    }
    if (Goal.SpeedMps > 0.0f) {
        TurnRad += SteerTowardGoal(Item, Goal, To.YawRad, PlaybackDeltaSec);
        const f32 MaxChange = Item.MotionSettings->MaxSpeedChangeRatio;
        const f32 SpeedRatio = glm::length(TravelM) / (Goal.SpeedMps * PlaybackDeltaSec);
        if (SpeedRatio > 1.0f - 2.0f * MaxChange) {
            TravelM *= std::clamp(1.0f / SpeedRatio, 1.0f - MaxChange, 1.0f + MaxChange);
        }
        if (Goal.TravelRad.has_value()) {
            const f32 OffRad = core::WrapSignedRad(*Goal.TravelRad - core::YawRadOfXz(TravelM));
            if (std::abs(OffRad) < glm::radians(Item.MotionSettings->Arrival.MaxTurnErrorDeg)) {
                TravelM = core::YawForwardXz(*Goal.TravelRad) * glm::length(TravelM);
            }
        }
    }
    // The capsule takes over the speed of a new clip as gradually as the body takes over its pose.
    const core::Vec2 ClipMps = TravelM / PlaybackDeltaSec;
    if (Jumped) {
        Motion.LeftoverMps = Motion.TravelMps - ClipMps;
    }
    Motion.LeftoverMps *= std::exp2(-PlaybackDeltaSec / std::max(1e-3f, Item.Animator->TransitionHalfLifeSec));
    Motion.TravelMps = ClipMps + Motion.LeftoverMps;
    TravelM = Motion.TravelMps * PlaybackDeltaSec;
    RootMotionDelta& Pending = Item.Run->PendingRootMotion;
    Pending.Active = true;
    Pending.LocalTranslationDelta += core::Vec3{TravelM.x, 0.0f, TravelM.y};
    Pending.YawDeltaRad += TurnRad;
}

void AccumulateMotionTurn(EvaluationWorkItem& Item, f32 PlaybackDeltaSec, bool Jumped) {
    const MotionMatchingState& Motion = Item.Run->MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    if (PlaybackDeltaSec <= 0.0f || Motion.ClipIndex < 0) {
        return;
    }
    const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
    const ClipStep Played = ClipStepEndingAt(Motion.ClipTimeSec, PlaybackDeltaSec * Playing.Variant.PlaybackScale);
    const MotionRoot From = SampleMotionRoot(Database, Playing.SourceIndex, Played.FromSec);
    const MotionRoot To = SampleMotionRoot(Database, Playing.SourceIndex, Played.ToSec);
    RootMotionDelta& Pending = Item.Run->PendingRootMotion;
    Pending.HasClipTurn = true;
    Pending.ClipTurnYawDeltaRad += core::WrapSignedRad(To.YawRad - From.YawRad);
    if (Item.MotionSettings->ClipMovesCapsule) {
        MoveCapsuleWithClip(Item, From, To, PlaybackDeltaSec, Jumped);
    }
}

}  // namespace

bool HasGroundedMotionDatabase(const EvaluationWorkItem& Item) noexcept {
    return Item.GraphPlayer != nullptr && Item.Graph != nullptr &&
        Item.Run->ActiveState == LocomotionAnimationState::Grounded && Item.MotionDatabasePtr &&
        !Item.MotionDatabasePtr->IsEmpty() && Item.MotionSettings != nullptr;
}

bool PlaysStateClip(const EvaluationWorkItem& Item) noexcept {
    return Item.Run->ActiveState != LocomotionAnimationState::Grounded ||
        (!HasGroundedMotionDatabase(Item) && Item.GraphSamples2D.empty());
}

void PredictLocomotionTrajectory(EvaluationWorkItem& Item) {
    LocomotionTrajectoryState& Trajectory = Item.Run->Trajectory;
    Trajectory.Predicted = Item.AnimatedPose && HasGroundedMotionDatabase(Item);
    if (Trajectory.Predicted) {
        Trajectory.Path = PredictEntityTrajectory(Item);
    }
}

namespace {

std::array<core::Mat4, 3> MeasureFeatureJoints(
    const EvaluationWorkItem& Item,
    std::span<const JointLocalTransform> Pose,
    AnimationWorkerScratch& Scratch
) {
    const auto& Joints = Item.Cache->Joints;
    ComputeModelMatrices(*Item.Skeleton, Pose, Scratch.SourceModelMatrices);
    return {
        Scratch.SourceModelMatrices[static_cast<usize>(Joints.Hips)],
        Scratch.SourceModelMatrices[static_cast<usize>(Joints.LeftFoot)],
        Scratch.SourceModelMatrices[static_cast<usize>(Joints.RightFoot)],
    };
}

FootPoseFeature MeasureFootPose(
    const EvaluationWorkItem& Item,
    std::span<const JointLocalTransform> Pose,
    std::span<const JointLocalTransform> PreviousPose,
    f32 DeltaSec,
    AnimationWorkerScratch& Scratch
) {
    const auto Measure = [&](std::span<const JointLocalTransform> Source) {
        const std::array<core::Mat4, 3> Joints = MeasureFeatureJoints(Item, Source, Scratch);
        const core::Vec3 Hips{Joints[0][3]};
        const core::Vec3 Ground{Hips.x, 0.0f, Hips.z};
        return std::array<core::Vec3, 2>{core::Vec3{Joints[1][3]} - Ground, core::Vec3{Joints[2][3]} - Ground};
    };
    FootPoseFeature Feature;
    Feature.PositionsM = Measure(Pose);
    const std::array<core::Vec3, 2> Previous = Measure(PreviousPose);
    for (usize Foot = 0; Foot < Previous.size(); ++Foot) {
        Feature.VelocitiesMps[Foot] = (Feature.PositionsM[Foot] - Previous[Foot]) / std::max(DeltaSec, 1e-4f);
    }
    return Feature;
}

FootPoseFeature MeasureShownFootPose(const EvaluationWorkItem& Item, f32 DeltaSec, AnimationWorkerScratch& Scratch) {
    const AnimatorRuntimeComponent& Run = *Item.Run;
    return MeasureFootPose(Item, LastBasePose(Run, *Item.MeshRun), Run.PreviousBasePoses, DeltaSec, Scratch);
}

std::optional<MotionShownPose> MeasureShownMotionPose(const EvaluationWorkItem& Item, f32 DeltaSec) {
    const AnimatorRuntimeComponent& Run = *Item.Run;
    const std::vector<JointLocalTransform>& Pose = LastBasePose(Run, *Item.MeshRun);
    if (Pose.empty() || Run.PreviousBasePoses.size() != Pose.size() || DeltaSec <= 0.0f) {
        return std::nullopt;
    }
    AnimationWorkerScratch& Scratch = WorkerScratch();
    const std::array<core::Mat4, 3> Previous = MeasureFeatureJoints(Item, Run.PreviousBasePoses, Scratch);
    const std::array<core::Mat4, 3> Now = MeasureFeatureJoints(Item, Pose, Scratch);
    const core::Vec2 VelocityMps = Item.Input->LocalMoveVelocityXzMps;
    const core::Vec3 TravelM = core::Vec3{VelocityMps.x, 0.0f, VelocityMps.y} * DeltaSec;
    return MotionShownPose{
        .HipsModel = Now[0],
        .FacingYawRad = Item.Input->LocalFacingYawRad.has_value() ? std::optional{0.0f} : std::nullopt,
        .LeftFootM = core::Vec3{Now[1][3]},
        .RightFootM = core::Vec3{Now[2][3]},
        .PreviousHipsM = core::Vec3{Previous[0][3]} - TravelM,
        .PreviousLeftFootM = core::Vec3{Previous[1][3]} - TravelM,
        .PreviousRightFootM = core::Vec3{Previous[2][3]} - TravelM,
        .DeltaSec = DeltaSec,
    };
}

struct PlayingMotion {
    bool HasClip = false;
    i64 Frame = -1;  // -1 without a database frame at the clip's time.
    bool Ended = true;  // The clip's time is past its last frame.

    [[nodiscard]] bool CanGoOn() const noexcept {
        return Frame >= 0 && !Ended;
    }
};

PlayingMotion AdvanceMotionClip(MotionMatchingState& Motion, const MotionDatabase& Database, f32 PlaybackDeltaSec) {
    if (!Motion.Active || Motion.ClipIndex < 0 || !std::cmp_less(Motion.ClipIndex, Database.Clips.size())) {
        return {};
    }
    const f32 TimeScale = Database.Clips[static_cast<usize>(Motion.ClipIndex)].Variant.PlaybackScale;
    Motion.ClipTimeSec += PlaybackDeltaSec * TimeScale;
    Motion.SinceSearchSec += PlaybackDeltaSec;
    const i64 Frame = FindMotionFrame(Database, static_cast<u32>(Motion.ClipIndex), Motion.ClipTimeSec);
    const bool Ended = Frame < 0 ||
        Motion.ClipTimeSec > Database.Frames[static_cast<usize>(Frame)].TimeSec + TimeScale / Database.SampleRateHz;
    return {.HasClip = true, .Frame = Frame, .Ended = Ended};
}

f32 SpeedAtTrajectoryEnd(const MotionTrajectoryQuery& Trajectory) {
    constexpr usize Last = MotionTrajectoryTimesSec.size() - 1;
    const f32 TravelM = glm::length(Trajectory.PositionsM[Last] - Trajectory.PositionsM[Last - 1]);
    return TravelM / (MotionTrajectoryTimesSec[Last] - MotionTrajectoryTimesSec[Last - 1]);
}

// The result refers to ExcludedSources.
MotionGaitQuery DescribeWantedGait(
    const MotionMatchingDescription& Settings,
    const MotionTrajectoryQuery& Trajectory,
    const MotionGoal& Goal,
    std::vector<u8>& ExcludedSources
) {
    MotionGaitQuery Gait{};
    Gait.SourceCosts = Settings.ClipCosts;
    if (Settings.Arrival.MissCost > 0.0f) {
        Gait.Goal = Goal;
        Gait.Arrival = Settings.Arrival;
    }
    Gait.MinRemainingSec = Settings.MinRemainingSec;
    if (Settings.GaitMismatchCost > 0.0f) {
        Gait.Running = SpeedAtTrajectoryEnd(Trajectory) > Settings.RunSpeedMps;
        Gait.MismatchCost = Settings.GaitMismatchCost;
        Gait.RunSpeedMps = Settings.GaitFromSpeed ? Settings.RunSpeedMps : 0.0f;
        Gait.FlightAlsoRuns = Settings.GaitFlightAlsoRuns;
    }
    if (Settings.ActivityMismatchCost > 0.0f) {
        Gait.Phase = WantedMotionActivity(Trajectory, Settings.Activities);
        Gait.ActivityMismatchCost = Settings.ActivityMismatchCost;
    }
    ExcludedSources.clear();
    if (!Settings.TurnClips.empty()) {
        const bool Turning = TrajectoryTurns(Trajectory, Settings.TurnClipMinDeg);
        ExcludeTurnClips(
            Settings.Clips,
            Turning ? std::span<const std::string>{} : Settings.TurnClips,
            ExcludedSources
        );
        Gait.ExcludedSources = ExcludedSources;
    }
    if (!Settings.AimClips.empty() && !Goal.TravelRad.has_value()) {
        ExcludedSources.resize(Settings.Clips.size());
        for (usize Source = 0; Source < ExcludedSources.size(); ++Source) {
            ExcludedSources[Source] |= Settings.AimClips[Source];
        }
        Gait.ExcludedSources = ExcludedSources;
    }
    return Gait;
}

[[nodiscard]] MotionWorldGoal ToWorldGoal(const EvaluationWorkItem& Item, const MotionGoal& Goal) {
    const f32 EntityYawRad = core::YawRadOf(Item.EntityWorldRotation * core::Axis::Forward);
    return {
        .YawRad = EntityYawRad + Goal.TurnRad,
        .TravelYawRad = Goal.TravelRad.has_value() ? std::optional{EntityYawRad + *Goal.TravelRad} : std::nullopt,
        .SpeedMps = Goal.SpeedMps,
    };
}

bool StartsStopsOrTurns(const MotionWorldGoal& From, const MotionWorldGoal& To, f32 TurnRad) {
    const bool Aims = From.TravelYawRad.has_value() && To.TravelYawRad.has_value();
    const bool Moves = From.SpeedMps > 0.0f;
    if (Moves != (To.SpeedMps > 0.0f) || From.TravelYawRad.has_value() != To.TravelYawRad.has_value()) {
        return true;
    }
    if (!Moves && !Aims) {
        return false;
    }
    return std::abs(core::WrapSignedRad(From.YawRad - To.YawRad)) >= TurnRad ||
        (Moves && Aims && std::abs(core::WrapSignedRad(*From.TravelYawRad - *To.TravelYawRad)) >= TurnRad);
}

// The playing clip was chosen for the goal that the player still asks for.
bool KeepsMotionGoal(const EvaluationWorkItem& Item, const MotionGoal& Goal) {
    constexpr f32 OtherTurnRad = 0.35f;
    constexpr f32 SameSpeedMps = 0.2f;
    const std::optional<MotionCommitment>& Chosen = Item.Run->MotionMatching.Commitment;
    return Chosen.has_value() && std::abs(Chosen->Goal.SpeedMps - Goal.SpeedMps) < SameSpeedMps &&
        !StartsStopsOrTurns(Chosen->Goal, ToWorldGoal(Item, Goal), OtherTurnRad);
}

// Going on with the playing clip until the next search would drag a foot or turn the body before the feet.
bool NeedsNewMotionAtOnce(const EvaluationWorkItem& Item, const MotionGoal& Goal) {
    constexpr f32 TurnsBackRad = glm::radians(150.0f);
    const std::optional<MotionWorldGoal>& Searched = Item.Run->MotionMatching.LastSearchedGoal;
    return Searched.has_value() && StartsStopsOrTurns(*Searched, ToWorldGoal(Item, Goal), TurnsBackRad);
}

void CommitToMotionGoal(EvaluationWorkItem& Item, const MotionGaitQuery& Gait) {
    MotionMatchingState& Motion = Item.Run->MotionMatching;
    Motion.Commitment.reset();
    if (Gait.Goal.has_value()) {
        const MotionArrival Arrival = FindMotionArrival(
                                          *Item.MotionDatabasePtr,
                                          static_cast<u32>(Motion.ClipIndex),
                                          Motion.ClipTimeSec,
                                          *Gait.Goal,
                                          Gait.Arrival
        )
                                          .value_or(MotionArrival{});
        const f32 TimeScale = Item.MotionDatabasePtr->Clips[static_cast<usize>(Motion.ClipIndex)].Variant.PlaybackScale;
        Motion.Commitment = MotionCommitment{
            .ArriveAtClipSec = Motion.ClipTimeSec + Arrival.AfterSec * TimeScale,
            .Goal = ToWorldGoal(Item, *Gait.Goal),
        };
    }
}

// How much cheaper another clip must be to replace the playing one.
f32 CostToLeavePlaying(const EvaluationWorkItem& Item, const MotionGaitQuery& Gait) {
    const MotionMatchingState& Motion = Item.Run->MotionMatching;
    const bool StillArrives = Gait.Goal.has_value() && Gait.Goal->SpeedMps > 0.0f && Motion.ClipIndex >= 0 &&
        KeepsMotionGoal(Item, *Gait.Goal) &&
        FindMotionArrival(
            *Item.MotionDatabasePtr,
            static_cast<u32>(Motion.ClipIndex),
            Motion.ClipTimeSec,
            *Gait.Goal,
            Gait.Arrival
        )
            .has_value();
    return std::max(Item.MotionSettings->MinCostImprovement, StillArrives ? Gait.Arrival.LeaveCost : 0.0f);
}

void JumpToMotionFrame(MotionMatchingState& Motion, const MotionDatabaseFrame& Target, bool FromClip) {
    Motion.JumpPending = true;
    Motion.JumpFromValid = FromClip;
    Motion.JumpFromClipIndex = Motion.ClipIndex;
    Motion.JumpFromTimeSec = Motion.ClipTimeSec;
    Motion.ClipIndex = static_cast<i32>(Target.ClipIndex);
    Motion.ClipTimeSec = Target.TimeSec;
    Motion.JumpCount += FromClip ? 1u : 0u;
    Motion.Active = true;
}

// Returns the frame to show from now on.
i64 SearchBetterMotionFrame(
    EvaluationWorkItem& Item,
    const MotionTrajectoryQuery& Trajectory,
    const PlayingMotion& Playing
) {
    constexpr f32 IgnoreNearPlayingSec = 0.2f;
    // A turn right round may go either way, whichever way the prediction turns.
    constexpr f32 EitherWayTurnRad = 0.95f * std::numbers::pi_v<f32>;
    MotionMatchingState& Motion = Item.Run->MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    const usize NoFrame = Database.Frames.size();
    const std::optional<MotionShownPose> Shown =
        Playing.Frame >= 0 ? std::nullopt : MeasureShownMotionPose(Item, Item.PlaybackDeltaSec);
    const MotionGoal Goal = FindMotionGoal(*Item.Input);
    const MotionGaitQuery Gait =
        DescribeWantedGait(*Item.MotionSettings, Trajectory, Goal, WorkerScratch().ExcludedMotionSources);
    std::array<f32, MotionFeatureCount> Query{};
    const auto SearchAlong = [&](const MotionTrajectoryQuery& Path) {
        BuildMotionQuery(
            Database,
            Playing.Frame >= 0 ? static_cast<usize>(Playing.Frame) : NoFrame,
            Shown.has_value() ? &*Shown : nullptr,
            Path,
            Query
        );
        return SearchMotionDatabase(
            Database,
            Query,
            Playing.HasClip ? Motion.ClipIndex : -1,
            Motion.ClipTimeSec,
            IgnoreNearPlayingSec,
            Gait
        );
    };
    MotionSearchResult Best = SearchAlong(Trajectory);
    if (std::abs(Goal.TurnRad) > EitherWayTurnRad) {
        MotionTrajectoryQuery OtherWay = Trajectory;
        for (usize Point = 0; Point < OtherWay.Directions.size(); ++Point) {
            OtherWay.PositionsM[Point].x = -OtherWay.PositionsM[Point].x;
            OtherWay.Directions[Point].x = -OtherWay.Directions[Point].x;
        }
        const std::array<f32, MotionFeatureCount> FirstQuery = Query;
        const MotionSearchResult Other = SearchAlong(OtherWay);
        if (Other.Cost < Best.Cost) {
            Best = Other;
        } else {
            Query = FirstQuery;
        }
    }
    const f32 PlayingCost = Playing.CanGoOn()
        ? MotionFrameCost(Database, Query, static_cast<usize>(Playing.Frame), Gait)
        : std::numeric_limits<f32>::infinity();
    const auto Breakdown = [&](usize Frame) {
        return MotionFrameCostBreakdown(Database, Query, Frame, Gait);
    };
    Motion.SinceSearchSec = 0.0f;
    Motion.LastSearchedGoal = ToWorldGoal(Item, Goal);
    Motion.LastQuery = Trajectory;
    Motion.LastCost = std::isfinite(PlayingCost) ? PlayingCost : Best.Cost;
    Motion.CurrentBreakdown = Breakdown(Playing.CanGoOn() ? static_cast<usize>(Playing.Frame) : NoFrame);
    Motion.BestBreakdown = Breakdown(Best.FrameIndex >= 0 ? static_cast<usize>(Best.FrameIndex) : NoFrame);
    if (Best.FrameIndex >= 0 && Best.Cost < PlayingCost - CostToLeavePlaying(Item, Gait)) {
        JumpToMotionFrame(Motion, Database.Frames[static_cast<usize>(Best.FrameIndex)], Playing.HasClip);
        CommitToMotionGoal(Item, Gait);
        Motion.LastCost = Best.Cost;
        return Best.FrameIndex;
    }
    return Playing.Frame;
}

const ResolvedClipRef& PlayingLandClip(const EvaluationWorkItem& Item) {
    const i32 Moving = Item.Run->LandingMovingClip;
    return Moving >= 0 && std::cmp_less(Moving, Item.MovingLandClips.size())
        ? Item.MovingLandClips[static_cast<usize>(Moving)]
        : Item.LandClip;
}

}  // namespace

bool JumpsBetweenMotions(const EvaluationWorkItem& Item, f32 PlaybackDeltaSec) noexcept {
    const MotionMatchingState& Motion = Item.Run->MotionMatching;
    return Motion.JumpPending && Motion.JumpFromValid && Motion.ClipIndex >= 0 && !Item.Run->BasePoses.empty() &&
        PlaybackDeltaSec > 0.0f;
}

// Both clips move through the jump, so the pose blends from the step of the left clip to that of the entered one.
void BeginMotionJumpInertialization(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    AnimatorRuntimeComponent& Run = *Item.Run;
    const MotionMatchingState& Motion = Run.MotionMatching;
    const std::vector<MotionDatabaseClip>& Clips = Item.MotionDatabasePtr->Clips;
    const auto FromClip = static_cast<usize>(Motion.JumpFromClipIndex);
    const auto ToClip = static_cast<usize>(Motion.ClipIndex);
    std::vector<JointLocalTransform>& ClipNow = Scratch.PoseA;
    std::vector<JointLocalTransform>& ClipPrevious = Scratch.PoseB;
    std::vector<JointLocalTransform>& LeftPrevious = Scratch.PoseC;
    std::vector<JointLocalTransform>& EnteredPrevious = Scratch.PoseD;

    const ClipStep Left =
        ClipStepEndingAt(Motion.JumpFromTimeSec, PlaybackDeltaSec * Clips[FromClip].Variant.PlaybackScale);
    SampleMotionMatchingClip(Item, FromClip, Left.ToSec, ClipNow, Scratch);
    SampleMotionMatchingClip(Item, FromClip, Left.FromSec, ClipPrevious, Scratch);
    StepPoseBack(ClipNow, ClipPrevious, Run.BasePoses, LeftPrevious);

    const ClipStep Entered =
        ClipStepEndingAt(Motion.ClipTimeSec, PlaybackDeltaSec * Clips[ToClip].Variant.PlaybackScale);
    SampleMotionMatchingClip(Item, ToClip, Entered.ToSec, ClipNow, Scratch);
    SampleMotionMatchingClip(Item, ToClip, Entered.FromSec, ClipPrevious, Scratch);
    StepPoseBack(ClipNow, ClipPrevious, Item.MeshRun->LocalPoses, EnteredPrevious);

    BeginPoseInertialization(
        Run.BasePoses,
        LeftPrevious,
        Item.MeshRun->LocalPoses,
        PlaybackDeltaSec,
        Run.Inertialization,
        EnteredPrevious
    );
}

bool LandClipStartsToFade(const EvaluationWorkItem& Item) {
    const f32 LandingTimeSec = Item.Run->LandingTimeSec;
    const ResolvedClipRef& Clip = PlayingLandClip(Item);
    if (LandingTimeSec < 0.0f || !Clip.Clip) {
        return false;
    }
    const f32 FadeStartSec = Clip.Clip->DurationSec - Item.LandingStateSettings->LandBlendOutSec;
    return LandingTimeSec >= FadeStartSec && LandingTimeSec - Item.PlaybackDeltaSec < FadeStartSec;
}

void AdvanceMotionMatching(EvaluationWorkItem& Item) {
    if (!Item.AnimatedPose || !HasGroundedMotionDatabase(Item) || Item.Run->MotionMatching.PlaysBlendSpace) {
        return;
    }
    MotionMatchingState& Motion = Item.Run->MotionMatching;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    Motion.JumpPending = false;
    MotionTrajectoryQuery Trajectory = Item.Run->Trajectory.Path;
    RebaseTrajectoryToShownRoot(Item, Trajectory);
    if (Settings.Weights.PastTrajectoryWeight > 0.0f) {
        ReadMotionRootHistory(Motion.History, Trajectory);
    }
    const PlayingMotion Playing = LandClipStartsToFade(Item)
        ? PlayingMotion{}
        : AdvanceMotionClip(Motion, *Item.MotionDatabasePtr, Item.PlaybackDeltaSec);
    const std::optional<MotionCommitment>& Chosen = Motion.Commitment;
    const MotionGoal Goal = FindMotionGoal(*Item.Input);
    const bool OnTheWay = Playing.HasClip && KeepsMotionGoal(Item, Goal) && Chosen.has_value() &&
        Motion.ClipTimeSec < Chosen->ArriveAtClipSec;
    const bool SearchDue = !OnTheWay &&
        (!Playing.CanGoOn() || NeedsNewMotionAtOnce(Item, Goal) || Motion.SinceSearchSec >= Settings.SearchIntervalSec);
    Motion.CurrentFrame = SearchDue ? SearchBetterMotionFrame(Item, Trajectory, Playing) : Playing.Frame;
}

namespace {

void SampleMotionMatchingPose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    AnimatorRuntimeComponent& Run = *Item.Run;
    MotionMatchingState& Motion = Run.MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    if (!Motion.Active || Motion.ClipIndex < 0) {
        InitializeBindPose(*Item.Skeleton, Item.MeshRun->LocalPoses);
        return;
    }
    const i64 CurrentFrame = Motion.CurrentFrame;
    SampleMotionMatchingClip(
        Item,
        static_cast<usize>(Motion.ClipIndex),
        Motion.ClipTimeSec,
        Item.MeshRun->LocalPoses,
        Scratch
    );
    AccumulateMotionTurn(Item, PlaybackDeltaSec, JumpsBetweenMotions(Item, PlaybackDeltaSec));
    EmitMotionMatchingFootsteps(Item, Scratch.SourceModelMatrices, PlaybackDeltaSec);
    UpdateMotionRootFollow(Item, PlaybackDeltaSec);
    RecordShownRoot(Item, PlaybackDeltaSec);
    RecordDebugPaths(Item);
    const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
    Item.Cache->LastActiveClipPath = Database.SourceClipPaths[Playing.SourceIndex];
    if (CurrentFrame >= 0) {
        Run.PoseOutput.ClipContacts = Database.Frames[static_cast<usize>(CurrentFrame)].FootStands;
        const std::span<const f32> Row = Database.Row(static_cast<usize>(CurrentFrame));
        const usize X = MotionFeatureHipsVelocityOffset;
        const usize Z = MotionFeatureHipsVelocityOffset + 2;
        const f32 FeatureSpeedMps = std::hypot(
            Row[X] * Database.Scale[X] + Database.Offset[X],
            Row[Z] * Database.Scale[Z] + Database.Offset[Z]
        );
        Item.Run->PoseOutput.ClipSpeedMps = Item.HasRootOffset ? 0.0f : FeatureSpeedMps / Playing.Variant.StrideScale();
    }
}

void SmoothBlendWeights(f32 HalfLifeSec, f32 DeltaSec, AnimatorRuntimeComponent& Run, std::vector<f32>& InOutWeights) {
    if (HalfLifeSec <= 1e-4f || Run.BlendWeights.size() != InOutWeights.size()) {
        Run.BlendWeights = InOutWeights;
        Run.BlendWeightsLeading = InOutWeights;
        return;
    }
    const f32 Follow = 1.0f - std::exp2(-std::max(0.0f, DeltaSec) / HalfLifeSec);
    for (usize Index = 0; Index < InOutWeights.size(); ++Index) {
        Run.BlendWeightsLeading[Index] += (InOutWeights[Index] - Run.BlendWeightsLeading[Index]) * Follow;
        Run.BlendWeights[Index] += (Run.BlendWeightsLeading[Index] - Run.BlendWeights[Index]) * Follow;
    }
    InOutWeights = Run.BlendWeights;
}

f32 SampleTurnAroundClip(
    const EvaluationWorkItem& Item,
    usize ClipIndex,
    f32 TimeSec,
    f32 FacingYawRad,
    std::vector<JointLocalTransform>& OutPose,
    AnimationWorkerScratch& Scratch
) {
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const i32 Hips = Item.Cache->Joints.Hips;
    SampleResolvedClip(Skeleton, Item.TurnAroundClips[ClipIndex], TimeSec, false, OutPose, Scratch, nullptr);
    ComputeModelMatrices(Skeleton, OutPose, Scratch.SourceModelMatrices);
    MotionRoot Root =
        ComputeMotionRoot(Scratch.SourceModelMatrices[static_cast<usize>(Hips)], BindModelRotation(Skeleton, Hips));
    const f32 ClipYawRad = Root.YawRad;
    Root.YawRad -= FacingYawRad;
    RemoveMotionRoot(Skeleton, Hips, Root, Scratch.SourceModelMatrices, OutPose);
    return ClipYawRad;
}

void StartTurnAround(EvaluationWorkItem& Item, f32 TurnRad, f32 PlaybackDeltaSec) {
    constexpr f32 EntryStepSec = 1.0f / 30.0f;
    AnimationWorkerScratch& Scratch = WorkerScratch();
    AnimatorRuntimeComponent& Run = *Item.Run;
    const f32 Sign = TurnRad >= 0.0f ? 1.0f : -1.0f;
    const FootPoseFeature Shown = MeasureShownFootPose(Item, PlaybackDeltaSec, Scratch);
    f32 BestDistanceM = std::numeric_limits<f32>::infinity();
    TurnAroundState Best{};
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    const bool Running = !Settings.RunClips.empty() && Item.Input->LocomotionSpeedMps >= Settings.RunSpeedMps;
    const usize FirstClip = Running ? Settings.Clips.size() : 0u;
    const usize EndClip = Running ? Item.TurnAroundClips.size() : Settings.Clips.size();
    for (usize ClipIndex = FirstClip; ClipIndex < EndClip; ++ClipIndex) {
        const f32 ClipSec = Item.TurnAroundClips[ClipIndex].Clip->DurationSec;
        const f32 StartYaw = SampleTurnAroundClip(Item, ClipIndex, 0.0f, 0.0f, Scratch.PoseA, Scratch);
        const f32 MiddleYaw = SampleTurnAroundClip(Item, ClipIndex, ClipSec * 0.5f, 0.0f, Scratch.PoseA, Scratch);
        if (core::WrapSignedRad(MiddleYaw - StartYaw) * Sign <= 0.0f) {
            continue;
        }
        const auto EntrySteps = static_cast<i32>(std::min(Settings.EntryWindowSec, ClipSec * 0.4f) / EntryStepSec);
        for (i32 Step = 1; Step < EntrySteps; ++Step) {
            const f32 TimeSec = static_cast<f32>(Step) * EntryStepSec;
            SampleTurnAroundClip(Item, ClipIndex, TimeSec, 0.0f, Scratch.PoseA, Scratch);
            SampleTurnAroundClip(Item, ClipIndex, TimeSec - EntryStepSec, 0.0f, Scratch.PoseB, Scratch);
            const FootPoseFeature Entry = MeasureFootPose(Item, Scratch.PoseA, Scratch.PoseB, EntryStepSec, Scratch);
            const f32 DistanceM = FootPoseDistanceM(Shown, Entry);
            if (DistanceM < BestDistanceM) {
                BestDistanceM = DistanceM;
                Best = TurnAroundState{
                    .Active = true,
                    .ClipIndex = static_cast<i32>(ClipIndex),
                    .ClipStartSec = TimeSec,
                };
            }
        }
    }
    if (Best.Active) {
        const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
        Best.StartYawRad = core::YawRadOf(Forward);
        Best.TurnYawRad = TurnRad;
        Run.TurnAround = Best;
    }
}

}  // namespace

void StepPoseBack(
    std::span<const JointLocalTransform> Now,
    std::span<const JointLocalTransform> Before,
    std::span<const JointLocalTransform> Shown,
    std::vector<JointLocalTransform>& OutPrevious
) {
    OutPrevious.assign(Shown.begin(), Shown.end());
    for (usize Joint = 0; Joint < std::min({OutPrevious.size(), Now.size(), Before.size()}); ++Joint) {
        JointLocalTransform& Previous = OutPrevious[Joint];
        Previous.Rotation = core::NormalizeOrIdentity(
            Before[Joint].Rotation * glm::inverse(Now[Joint].Rotation) * Shown[Joint].Rotation
        );
        Previous.Translation += Before[Joint].Translation - Now[Joint].Translation;
    }
}

void ExcludeTurnClips(
    std::span<const std::string> Clips,
    std::span<const std::string> ExcludedClips,
    std::vector<u8>& OutExcluded
) {
    OutExcluded.resize(Clips.size());
    std::ranges::transform(Clips, OutExcluded.begin(), [&](const std::string& Clip) {
        return static_cast<u8>(std::ranges::find(ExcludedClips, Clip) != ExcludedClips.end() ? 1 : 0);
    });
}

AirPoseBlend ComputeAirPoseBlend(
    f32 SinceAirStartSec,
    f32 AirBlendSec,
    f32 VerticalSpeedMps,
    f32 AirRiseSpeedMps,
    f32 AirFallSpeedMps
) noexcept {
    return {
        .Weight = std::clamp(SinceAirStartSec / AirBlendSec, 0.0f, 1.0f),
        .NormalizedClipTime =
            std::clamp((AirRiseSpeedMps - VerticalSpeedMps) / (AirRiseSpeedMps + AirFallSpeedMps), 0.0f, 1.0f),
    };
}

std::optional<f32> LandPoseWeight(f32 LandingTimeSec, f32 ClipDurationSec, f32 LandBlendOutSec) noexcept {
    if (LandingTimeSec < 0.0f) {
        return std::nullopt;
    }
    const f32 Weight = std::clamp((ClipDurationSec - LandingTimeSec) / LandBlendOutSec, 0.0f, 1.0f);
    if (Weight <= 0.0f) {
        return std::nullopt;
    }
    return Weight;
}

bool TrajectoryTurns(const MotionTrajectoryQuery& Trajectory, f32 MinTurnDeg) noexcept {
    const f32 MinCos = std::cos(glm::radians(MinTurnDeg));
    const core::Vec2 Facing = core::YawForwardXz(0.0f);
    const core::Vec2 Last = Trajectory.PositionsM.back() - Trajectory.PositionsM[Trajectory.PositionsM.size() - 2];
    bool Turning = glm::dot(Last, Facing) <= MinCos * glm::length(Last) && glm::length(Last) > 0.0f;
    for (const core::Vec2& Direction : Trajectory.Directions) {
        Turning = Turning || glm::dot(Direction, Facing) <= MinCos * glm::length(Direction);
    }
    return Turning;
}

void BlendAirPose(EvaluationWorkItem& Item) {
    const AnimatorRuntimeComponent& Run = *Item.Run;
    const LocomotionAdjustmentState& Motion = Item.Run->Locomotion;
    if (!Item.AirStateClip.Clip || !Motion.HasLastEntity) {
        return;
    }
    const f32 VerticalSpeedMps = Item.SinceLastEvaluationSec > 0.0f
        ? static_cast<f32>(Item.PositionOnGround.OffsetFrom(Motion.LastEntityWorld).y) / Item.SinceLastEvaluationSec
        : Motion.LastVelocityMps.y;
    const AirPoseBlend Air = ComputeAirPoseBlend(
        Run.StateLocalTimeSec - Item.StateSettings->AirStartSec,
        Item.StateSettings->AirBlendSec,
        VerticalSpeedMps,
        Item.StateSettings->AirRiseSpeedMps,
        Item.StateSettings->AirFallSpeedMps
    );
    AnimationWorkerScratch& Scratch = WorkerScratch();
    SampleResolvedClip(
        *Item.Skeleton,
        Item.AirStateClip,
        Air.NormalizedClipTime * Item.AirStateClip.Clip->DurationSec,
        false,
        Scratch.PoseA,
        Scratch,
        nullptr
    );
    BlendLocalPoses(Item.MeshRun->LocalPoses, Scratch.PoseA, Air.Weight, Scratch.PoseB);
    Item.MeshRun->LocalPoses.swap(Scratch.PoseB);
}

void BlendLandPose(EvaluationWorkItem& Item) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    const ResolvedClipRef& Clip = PlayingLandClip(Item);
    const std::optional<f32> Weight = Clip.Clip && Run.ActiveState == LocomotionAnimationState::Grounded
        ? LandPoseWeight(Run.LandingTimeSec, Clip.Clip->DurationSec, Item.LandingStateSettings->LandBlendOutSec)
        : std::nullopt;
    if (!Weight) {
        Run.LandingTimeSec = -1.0f;
        Item.Cache->LastLandingClipPath.clear();
        return;
    }
    Item.Cache->LastLandingClipPath = Clip.Clip->LogicalPath;
    if (*Weight > 0.5f) {
        Run.PoseOutput.ClipContacts = {};
    }
    AnimationWorkerScratch& Scratch = WorkerScratch();
    SampleResolvedClip(*Item.Skeleton, Clip, Run.LandingTimeSec, false, Scratch.PoseA, Scratch, nullptr);
    BlendLocalPoses(Item.MeshRun->LocalPoses, Scratch.PoseA, *Weight, Item.MeshRun->LocalPoses);
}

f32 StateStartSec(const EvaluationWorkItem& Item) {
    const LocomotionAdjustmentState& Motion = Item.Run->Locomotion;
    const bool Falling = Motion.HasLastEntity && Item.PositionOnGround.OffsetFrom(Motion.LastEntityWorld).y < -1e-3f;
    return Falling ? Item.StateSettings->FallStartSec : 0.0f;
}

i32 ChooseMovingStateClip(const EvaluationWorkItem& Item, f32 StartSec, f32 PlaybackDeltaSec) {
    constexpr f32 StepSec = 1.0f / ClipProbeRateHz;
    const AnimatorRuntimeComponent& Run = *Item.Run;
    const auto& Joints = Item.Cache->Joints;
    const usize JointCount = Item.Skeleton->Joints.size();
    if (Item.Input->LocomotionSpeedMps < Item.StateSettings->MovingSpeedMps || Joints.Hips < 0 || Joints.LeftFoot < 0 ||
        Joints.RightFoot < 0 || LastBasePose(Run, *Item.MeshRun).size() != JointCount ||
        Run.PreviousBasePoses.size() != JointCount) {
        return -1;
    }
    AnimationWorkerScratch& Scratch = WorkerScratch();
    const FootPoseFeature Shown = MeasureShownFootPose(Item, PlaybackDeltaSec, Scratch);
    i32 Best = -1;
    f32 BestDistanceM = std::numeric_limits<f32>::infinity();
    for (usize Index = 0; Index < Item.MovingStateClips.size(); ++Index) {
        const ResolvedClipRef& Ref = Item.MovingStateClips[Index];
        if (!Ref.Clip) {
            continue;
        }
        SampleResolvedClip(*Item.Skeleton, Ref, StartSec, false, Scratch.PoseA, Scratch, nullptr);
        SampleResolvedClip(*Item.Skeleton, Ref, StartSec + StepSec, false, Scratch.PoseB, Scratch, nullptr);
        const f32 DistanceM =
            FootPoseDistanceM(Shown, MeasureFootPose(Item, Scratch.PoseB, Scratch.PoseA, StepSec, Scratch));
        if (DistanceM < BestDistanceM) {
            BestDistanceM = DistanceM;
            Best = static_cast<i32>(Index);
        }
    }
    return Best;
}

namespace {

core::Vec2 ForwardVelocityWhileSteered(const LocomotionInputRuntimeComponent& Input) {
    const core::Vec2& VelocityMps = Input.LocalMoveVelocityXzMps;
    if (glm::dot(VelocityMps, VelocityMps) <= 1e-4f && Input.LocomotionSpeedMps > 0.02f) {
        return core::YawForwardXz(0.0f) * Input.LocomotionSpeedMps;
    }
    return glm::length(Input.LocalMoveInput) > 0.05f ? core::YawForwardXz(0.0f) * glm::length(VelocityMps)
                                                     : VelocityMps;
}

}  // namespace

namespace {

bool IsMovingClip(const EvaluateSampleInput& Sample) noexcept {
    return glm::length(Sample.VelocityLocal) > 0.1f && Sample.Ref.Clip != nullptr;
}

const EvaluateSampleInput* FindHeaviestMovingClip(
    std::span<const EvaluateSampleInput> Samples,
    std::span<const f32> Weights
) {
    const EvaluateSampleInput* Heaviest = nullptr;
    f32 HeaviestWeight = -std::numeric_limits<f32>::infinity();
    for (usize Index = 0; Index < std::min(Weights.size(), Samples.size()); ++Index) {
        if (IsMovingClip(Samples[Index]) && Weights[Index] > HeaviestWeight) {
            Heaviest = &Samples[Index];
            HeaviestWeight = Weights[Index];
        }
    }
    return Heaviest;
}

const EvaluateSampleInput* FindClosestMovingClip(
    std::span<const EvaluateSampleInput> Samples,
    const core::Vec2& VelocityMps
) {
    const EvaluateSampleInput* Closest = nullptr;
    f32 ClosestMps = std::numeric_limits<f32>::infinity();
    for (const EvaluateSampleInput& Sample : Samples) {
        const f32 OffMps = glm::length(Sample.VelocityLocal - VelocityMps);
        if (IsMovingClip(Sample) && OffMps < ClosestMps) {
            Closest = &Sample;
            ClosestMps = OffMps;
        }
    }
    return Closest;
}

// The foot on the side of a wide turn swings first.
bool StepsIntoTurn(const EvaluationWorkItem& Item, const FootPoseFeature& Feet) {
    const core::Vec2& Intent = Item.Input->LocalMoveInput;
    if (std::abs(RemainingTurnRad(Intent)) <= core::ToRadians(Item.Graph->FirstStepTurnDeg).Value) {
        return true;
    }
    const usize FootOnTurnSide = Intent.x < 0.0f ? 0u : 1u;
    return glm::dot(Feet.VelocitiesMps[FootOnTurnSide], core::Axis::Forward) >
        glm::dot(Feet.VelocitiesMps[1u - FootOnTurnSide], core::Axis::Forward);
}

}  // namespace

void MatchPhaseToShownPose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec, bool Standing) {
    constexpr i32 PhaseSteps = 24;
    AnimationWorkerScratch& Scratch = WorkerScratch();
    const std::vector<f32>& Weights = Item.Run->BlendWeights;
    const EvaluateSampleInput* Matched = Weights.empty() || Standing
        ? FindClosestMovingClip(Item.GraphSamples2D, ForwardVelocityWhileSteered(*Item.Input))
        : FindHeaviestMovingClip(Item.GraphSamples2D, Weights);
    if (Matched == nullptr) {
        return;
    }
    const ResolvedClipRef& Ref = Matched->Ref;
    const f32 DurationSec = Ref.Clip->DurationSec;
    const FootPoseFeature Shown = MeasureShownFootPose(Item, PlaybackDeltaSec, Scratch);
    f32 BestDistanceM = std::numeric_limits<f32>::infinity();
    for (i32 Step = 0; Step < PhaseSteps; ++Step) {
        const f32 Phase = static_cast<f32>(Step) / static_cast<f32>(PhaseSteps);
        const f32 TimeSec = Phase * DurationSec;
        const f32 BeforeSec = TimeSec + DurationSec - PlaybackDeltaSec;
        SampleResolvedClip(*Item.Skeleton, Ref, TimeSec, true, Scratch.PoseA, Scratch, nullptr);
        SampleResolvedClip(*Item.Skeleton, Ref, BeforeSec, true, Scratch.PoseB, Scratch, nullptr);
        FootPoseFeature Candidate = MeasureFootPose(Item, Scratch.PoseA, Scratch.PoseB, PlaybackDeltaSec, Scratch);
        if (Standing) {
            if (!StepsIntoTurn(Item, Candidate)) {
                continue;
            }
            Candidate.VelocitiesMps = Shown.VelocitiesMps;
        }
        const f32 DistanceM = FootPoseDistanceM(Shown, Candidate);
        if (DistanceM < BestDistanceM) {
            BestDistanceM = DistanceM;
            Item.Run->NormalizedPhase = Phase;
        }
    }
}

namespace {

void MatchFirstStep(EvaluationWorkItem& Item, const core::Vec2& VelocityMps, f32 PlaybackDeltaSec) {
    constexpr f32 StartSpeedMps = 0.05f;
    constexpr f32 StandingWeight = 0.001f;
    const AnimatorRuntimeComponent& Run = *Item.Run;
    const auto& Joints = Item.Cache->Joints;
    const usize JointCount = Item.Skeleton->Joints.size();
    if (PlaybackDeltaSec <= 0.0f || glm::length(VelocityMps) < StartSpeedMps ||
        Run.BlendWeights.size() != Item.GraphSamples2D.size() || Joints.Hips < 0 || Joints.LeftFoot < 0 ||
        Joints.RightFoot < 0 || LastBasePose(Run, *Item.MeshRun).size() != JointCount ||
        Run.PreviousBasePoses.size() != JointCount) {
        return;
    }
    f32 MovingWeight = 0.0f;
    for (usize Index = 0; Index < Run.BlendWeights.size(); ++Index) {
        MovingWeight += glm::length(Item.GraphSamples2D[Index].VelocityLocal) > 0.1f ? Run.BlendWeights[Index] : 0.0f;
    }
    if (MovingWeight < StandingWeight) {
        MatchPhaseToShownPose(Item, PlaybackDeltaSec, true);
    }
}

}  // namespace

void UpdateSteadyGaitBlend(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    MotionMatchingState& Motion = Run.MotionMatching;
    const usize JointCount = Item.Skeleton->Joints.size();
    const bool Hybrid = HasGroundedMotionDatabase(Item) && Item.MotionSettings->SteadyGaitBlend &&
        !Item.GraphSamples2D.empty() && Item.MeshRun->LocalPoses.size() == JointCount &&
        Run.PreviousBasePoses.size() == JointCount;
    if (!Hybrid) {
        Motion.PlaysBlendSpace = false;
        Motion.SteadyGaitSec = 0.0f;
        return;
    }
    if (PlaybackDeltaSec <= 0.0f || !Run.Trajectory.Predicted || Run.PendingInertialization) {
        return;
    }
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const bool RootOnCapsule = !Motion.HasRootFollow ||
        (glm::length(Motion.RootOffsetM) <= Settings.SteadyGaitMaxRootOffsetM &&
         std::abs(Motion.RootYawOffsetRad) <= glm::radians(Settings.SteadyGaitMaxTurnDeg) * 0.5f);
    const bool Steady =
        PredictsSteadyGait(Run.Trajectory.Path, glm::radians(Settings.SteadyGaitMaxTurnDeg), Settings.Activities) &&
        RootOnCapsule;
    Motion.SteadyGaitSec = Steady ? Motion.SteadyGaitSec + PlaybackDeltaSec : 0.0f;
    const bool WantBlend = Motion.PlaysBlendSpace ? Steady : Motion.SteadyGaitSec >= Settings.SteadyGaitHoldSec;
    if (WantBlend == Motion.PlaysBlendSpace) {
        return;
    }
    Run.FrozenTransitionPose = LastBasePose(Run, *Item.MeshRun);
    Run.PendingInertialization = true;
    ++Motion.SourceSwitchCount;
    Motion.PlaysBlendSpace = WantBlend;
    Motion.SteadyGaitSec = 0.0f;
    Motion.Active = false;
    Motion.History = MotionRootHistory{};
    if (WantBlend) {
        Run.BlendWeights.clear();
        MatchPhaseToShownPose(Item, PlaybackDeltaSec);
    }
}

namespace {

bool CanTurnAround(const EvaluationWorkItem& Item) {
    const AnimatorRuntimeComponent& Run = *Item.Run;
    const auto& Joints = Item.Cache->Joints;
    const bool PlaysGroundedGraph = Item.Graph != nullptr && Item.MotionDatabasePtr == nullptr &&
        Run.ActiveState == LocomotionAnimationState::Grounded && !Run.PendingInertialization;
    const bool HasClip = std::cmp_less(Run.TurnAround.ClipIndex, Item.TurnAroundClips.size());
    const bool HasFeet = Joints.Hips >= 0 && Joints.LeftFoot >= 0 && Joints.RightFoot >= 0;
    const usize JointCount = Item.Skeleton->Joints.size();
    const bool HasPoses = Item.MeshRun->LocalPoses.size() == JointCount && Run.PreviousBasePoses.size() == JointCount;
    return PlaysGroundedGraph && HasClip && HasFeet && HasPoses;
}

bool HasMoveIntent(const EvaluationWorkItem& Item) {
    return glm::length(Item.Input->LocalMoveInput) > 0.05f;
}

bool IsTurnAroundOver(const EvaluationWorkItem& Item) {
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    const TurnAroundState& Turn = Item.Run->TurnAround;
    const f32 WantedYawRad =
        core::YawRadOf(Item.EntityWorldRotation * core::Axis::Forward) + RemainingTurnRad(Item.Input->LocalMoveInput);
    const f32 GoalErrorRad = core::WrapSignedRad(WantedYawRad - Turn.StartYawRad - Turn.TurnYawRad);
    return !HasMoveIntent(Item) || std::abs(GoalErrorRad) > core::ToRadians(Settings.CancelAngleDeg).Value ||
        Turn.ElapsedSec >= Settings.DurationSec;
}

bool WantsTurnAround(const EvaluationWorkItem& Item) {
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    const LocomotionInputRuntimeComponent& Input = *Item.Input;
    const bool MovesAgainstIntent = glm::dot(Input.LocalMoveVelocityXzMps, Input.LocalMoveInput) < 0.0f;
    return !Input.Crouching && HasMoveIntent(Item) && MovesAgainstIntent &&
        Input.LocomotionSpeedMps >= Settings.MinSpeedMps &&
        std::abs(RemainingTurnRad(Input.LocalMoveInput)) >= glm::radians(Settings.MinAngleDeg.Value);
}

}  // namespace

void UpdateTurnAround(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    if (!CanTurnAround(Item)) {
        Run.TurnAround = TurnAroundState{};
        return;
    }
    if (PlaybackDeltaSec <= 0.0f) {
        return;
    }
    bool PoseJumps = false;
    if (Run.TurnAround.Active) {
        Run.TurnAround.ElapsedSec += PlaybackDeltaSec;
    } else if (Run.TurnAround.SinceEndSec.has_value()) {
        *Run.TurnAround.SinceEndSec += PlaybackDeltaSec;
    }
    if (Run.TurnAround.Active && IsTurnAroundOver(Item)) {
        Run.TurnAround = TurnAroundState{.SinceEndSec = 0.0f};
        MatchPhaseToShownPose(Item, PlaybackDeltaSec);
        PoseJumps = true;
    }
    if (!Run.TurnAround.Active && WantsTurnAround(Item)) {
        StartTurnAround(Item, RemainingTurnRad(Item.Input->LocalMoveInput), PlaybackDeltaSec);
        PoseJumps = PoseJumps || Run.TurnAround.Active;
    }
    if (PoseJumps) {
        Run.FrozenTransitionPose = LastBasePose(Run, *Item.MeshRun);
        Run.PendingInertialization = true;
    }
}

namespace {

std::array<bool, 2> FindClipContacts(
    const EvaluationWorkItem& Item,
    const ResolvedClipRef& Clip,
    f32 TimeSec,
    AnimationWorkerScratch& Scratch
) {
    constexpr f32 StepSec = 1.0f / ClipProbeRateHz;
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    const auto& Joints = Item.Cache->Joints;
    const std::array<i32, 2> Balls{
        Joints.LeftToes >= 0 ? Joints.LeftToes : Joints.LeftFoot,
        Joints.RightToes >= 0 ? Joints.RightToes : Joints.RightFoot,
    };
    const auto Measure = [&](f32 AtSec) {
        SampleResolvedClip(*Item.Skeleton, Clip, AtSec, false, Scratch.PoseA, Scratch, nullptr);
        ComputeModelMatrices(*Item.Skeleton, Scratch.PoseA, Scratch.SourceModelMatrices);
        return std::array<core::Vec3, 2>{
            core::Vec3{Scratch.SourceModelMatrices[static_cast<usize>(Balls[0])][3]},
            core::Vec3{Scratch.SourceModelMatrices[static_cast<usize>(Balls[1])][3]},
        };
    };
    const std::array<core::Vec3, 2> Before = Measure(std::max(0.0f, TimeSec - StepSec));
    const std::array<core::Vec3, 2> Now = Measure(TimeSec);
    std::array<bool, 2> Contacts{};
    for (usize Foot = 0; Foot < Contacts.size(); ++Foot) {
        const core::Vec3 Moved = Now[Foot] - Before[Foot];
        Contacts[Foot] = Now[Foot].y <= Settings.ContactHeightM &&
            std::hypot(Moved.x, Moved.z) <= Settings.ContactSpeedMps * StepSec;
    }
    return Contacts;
}

void ApplyTurnAroundPose(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    const TurnAroundState& Turn = Item.Run->TurnAround;
    if (!Turn.Active) {
        if (Turn.SinceEndSec.has_value()) {
            Item.Run->PoseOutput.ClipSpeedMps = std::lerp(
                Item.Input->LocomotionSpeedMps,
                Item.Run->PoseOutput.ClipSpeedMps,
                glm::smoothstep(0.0f, Item.Graph->TurnAround.StrideReturnSec, *Turn.SinceEndSec)
            );
        }
        return;
    }
    const auto ClipIndex = static_cast<usize>(Turn.ClipIndex);
    const f32 EndSec = Item.TurnAroundClips[ClipIndex].Clip->DurationSec;
    const f32 Fraction = std::clamp(Turn.ElapsedSec / Item.Graph->TurnAround.DurationSec, 0.0f, 1.0f);
    const f32 TimeSec = Turn.ClipStartSec + (EndSec - Turn.ClipStartSec) * Fraction;
    const f32 Sign = Turn.TurnYawRad >= 0.0f ? 1.0f : -1.0f;
    const f32 StartYaw = SampleTurnAroundClip(Item, ClipIndex, Turn.ClipStartSec, 0.0f, Scratch.PoseA, Scratch);
    const f32 EndYaw = SampleTurnAroundClip(Item, ClipIndex, EndSec, 0.0f, Scratch.PoseA, Scratch);
    const f32 NowYaw = SampleTurnAroundClip(Item, ClipIndex, TimeSec, 0.0f, Scratch.PoseA, Scratch);
    const f32 ClipTurnRad = ContinuousTurnRad(EndYaw, StartYaw, Sign);
    const f32 Progress = ContinuousTurnRad(NowYaw, StartYaw, Sign) / (Sign * std::max(0.5f, Sign * ClipTurnRad));
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    const f32 FacingYaw = Turn.StartYawRad + Turn.TurnYawRad * Progress - core::YawRadOf(Forward);
    SampleTurnAroundClip(Item, ClipIndex, TimeSec, FacingYaw, Item.MeshRun->LocalPoses, Scratch);
    Item.Run->PoseOutput.ClipContacts = FindClipContacts(Item, Item.TurnAroundClips[ClipIndex], TimeSec, Scratch);
    Item.Run->PoseOutput.ClipSpeedMps = 0.0f;
}

[[nodiscard]] core::Vec2 BlendedClipVelocity(const EvaluationWorkItem& Item, std::span<const f32> Weights) {
    core::Vec2 Velocity{0.0f, 0.0f};
    for (usize Index = 0; Index < std::min(Weights.size(), Item.GraphSamples2D.size()); ++Index) {
        Velocity += Weights[Index] * Item.GraphSamples2D[Index].VelocityLocal;
    }
    return Velocity;
}

[[nodiscard]] f32 BlendedCycleSec(const EvaluationWorkItem& Item, std::span<const f32> Weights) {
    f32 WeightedDuration = 0.0f;
    f32 MovingWeight = 0.0f;
    for (usize Index = 0; Index < std::min(Weights.size(), Item.GraphSamples2D.size()); ++Index) {
        const EvaluateSampleInput& Sample = Item.GraphSamples2D[Index];
        if (Weights[Index] > 1e-4f && Sample.Ref.Clip && !IsStanding(Sample) && Sample.Ref.Clip->DurationSec > 0.05f) {
            WeightedDuration += Weights[Index] * (Sample.Ref.Clip->DurationSec / std::max(0.1f, Sample.PlaybackScale));
            MovingWeight += Weights[Index];
        }
    }
    return (MovingWeight > 1e-3f) ? (WeightedDuration / MovingWeight) : 1.0f;
}

void SendLocomotionNotifies(EvaluationWorkItem& Item, f32 PreviousPhase, f32 PlanarSpeedMps) {
    const f32 Phase = Item.Run->NormalizedPhase;
    for (const AnimationNotifyTriggerDescription& Notify : Item.Graph->LocomotionNotifies) {
        if (PlanarSpeedMps >= Notify.MinSpeedMps &&
            DidPhaseCrossThreshold(PreviousPhase, Phase, Notify.NormalizedPhase)) {
            Item.Cache->LocalNotifies.push_back(
                AnimationNotifyMessage{
                    .Source = {},
                    .EventName = Notify.EventName,
                    .NormalizedPhase = Phase,
                    .LocomotionSpeedMps = PlanarSpeedMps,
                }
            );
        }
    }
}

void BlendSamplePoses(EvaluationWorkItem& Item, std::span<const f32> Weights) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    const AnimatorRuntimeComponent& Run = *Item.Run;
    std::vector<JointLocalTransform>& Pose = Item.MeshRun->LocalPoses;
    f32 BlendedWeight = 0.0f;
    for (usize Index = 0; Index < std::min(Weights.size(), Item.GraphSamples2D.size()); ++Index) {
        const f32 Weight = Weights[Index];
        if (Weight <= 1e-4f) {
            continue;
        }
        const EvaluateSampleInput& Sample = Item.GraphSamples2D[Index];
        const f32 TimeSec = (IsStanding(Sample) || !Sample.Ref.Clip)
            ? Run.CurrentTimeSec
            : (Run.NormalizedPhase * Sample.Ref.Clip->DurationSec);
        if (BlendedWeight == 0.0f) {
            SampleResolvedClip(*Item.Skeleton, Sample.Ref, TimeSec, true, Pose, Scratch, &Item.Cache->ClipMorphs);
            BlendedWeight = Weight;
            continue;
        }
        SampleResolvedClip(*Item.Skeleton, Sample.Ref, TimeSec, true, Scratch.PoseA, Scratch);
        BlendedWeight += Weight;
        BlendLocalPoses(Pose, Scratch.PoseA, Weight / BlendedWeight, Scratch.PoseB);
        Pose.swap(Scratch.PoseB);
    }
    if (BlendedWeight == 0.0f) {
        InitializeBindPose(*Item.Skeleton, Pose);
    }
}

void SampleBlendSpacePose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimationCacheRuntimeComponent& Cache = *Item.Cache;
    AnimatorRuntimeComponent& Run = *Item.Run;
    std::vector<f32>& Weights = WorkerScratch().BlendWeights;
    if (Run.MotionMatching.PlaysBlendSpace) {
        FadeMotionRootOffset(Item, PlaybackDeltaSec);
    }
    const core::Vec2 QueryVelocity = ForwardVelocityWhileSteered(*Item.Input);
    MatchFirstStep(Item, QueryVelocity, PlaybackDeltaSec);
    EvaluateBlendSpace2DWeights(Item.Graph->LocomotionSamples2D, QueryVelocity, Weights);
    SmoothBlendWeights(Item.Graph->BlendWeightHalfLifeSec, PlaybackDeltaSec, Run, Weights);
    Cache.LastBlendWeights2D = Weights;

    const core::Vec2 ClipVelocity = BlendedClipVelocity(Item, Weights);
    Run.PoseOutput.ClipSpeedMps = glm::length(ClipVelocity);
    if (Run.PoseOutput.ClipSpeedMps > 0.1f) {
        Run.PoseOutput.ClipDirection = ClipVelocity / Run.PoseOutput.ClipSpeedMps;
    }

    const f32 PreviousPhase = Run.NormalizedPhase;
    const f32 CycleSec = BlendedCycleSec(Item, Weights);
    if (CycleSec > 1e-4f && std::abs(PlaybackDeltaSec) > 0.0f) {
        Run.NormalizedPhase = std::fmod(Run.NormalizedPhase + (PlaybackDeltaSec / CycleSec), 1.0f);
        if (Run.NormalizedPhase < 0.0f) {
            Run.NormalizedPhase += 1.0f;
        }
    }
    if (PlaybackDeltaSec > 0.0f) {
        const f32 PlanarSpeedMps = std::max(Item.Input->LocomotionSpeedMps, glm::length(QueryVelocity));
        SendLocomotionNotifies(Item, PreviousPhase, PlanarSpeedMps);
    }
    BlendSamplePoses(Item, Weights);
    ApplyTurnAroundPose(Item);
}

[[nodiscard]] std::optional<RootMotionSpan> SampleActiveStatePose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    const AnimatorRuntimeComponent& Run = *Item.Run;
    SampleResolvedClip(
        *Item.Skeleton,
        Item.ActiveStateClip,
        Run.StateLocalTimeSec,
        Item.StateSettings->Looping,
        Item.MeshRun->LocalPoses,
        WorkerScratch(),
        &Item.Cache->ClipMorphs
    );
    BlendAirPose(Item);
    if (!Item.ActiveStateClip.Clip) {
        return std::nullopt;
    }
    Item.Cache->LastActiveClipPath = Item.ActiveStateClip.Clip->LogicalPath;
    if (!Item.StateSettings->ExtractRootMotion) {
        return std::nullopt;
    }
    return RootMotionSpan{
        .Clip = Item.ActiveStateClip,
        .PreviousTimeSec = std::max(0.0f, Run.StateLocalTimeSec - PlaybackDeltaSec),
        .CurrentTimeSec = Run.StateLocalTimeSec,
        .Looping = Item.StateSettings->Looping,
    };
}

}  // namespace

std::optional<RootMotionSpan> SampleAnimationGraphPose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimatorRuntimeComponent& Run = *Item.Run;
    if (Run.ActiveState != LocomotionAnimationState::Grounded) {
        FadeMotionRootOffset(Item, PlaybackDeltaSec);
        Run.MotionMatching.Active = false;
        Run.MotionMatching.History = MotionRootHistory{};
        Run.BlendWeights.clear();
        return SampleActiveStatePose(Item, PlaybackDeltaSec);
    }
    if (HasGroundedMotionDatabase(Item) && !Run.MotionMatching.PlaysBlendSpace) {
        SampleMotionMatchingPose(Item, PlaybackDeltaSec);
        return std::nullopt;
    }
    if (Item.GraphSamples2D.empty()) {
        return SampleActiveStatePose(Item, PlaybackDeltaSec);
    }
    SampleBlendSpacePose(Item, PlaybackDeltaSec);
    return std::nullopt;
}

}  // namespace plana::anim
