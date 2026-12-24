#include <numbers>

#include "AnimationEvaluation.h"

namespace plana::anim {

namespace {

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
    const i32 Hips = Item.State->Joints.Hips;
    if (Hips < 0 || std::cmp_greater_equal(Hips, OutPose.size())) {
        return;
    }
    ComputeModelMatrices(Skeleton, OutPose, Scratch.SourceModelMatrices);
    const MotionRoot Root = SampleMotionRoot(*Item.MotionDatabasePtr, static_cast<u32>(Source), TimeSec);
    RemoveMotionRoot(Skeleton, Hips, Root, Scratch.SourceModelMatrices, OutPose);
}

MotionTrajectoryQuery PredictEntityTrajectory(EvaluationWorkItem& Item) {
    const f32 DeltaSec = Item.EffectiveDeltaSec;
    LocomotionTrajectoryState& Motion = Item.Carried->Trajectory;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const core::Vec2 Velocity = Item.Input->LocalMoveVelocityXzMps;
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    const f32 YawRad = core::YawOf(Forward);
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
        return PredictGroundTrajectory(Velocity, Intent, Item.Input->LocalFacingYawRad, glm::length(Goal), Limits);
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
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const f32 SwitchMarginM = Item.MotionSettings->FootstepMarginM;
    const std::array<i32, 2> Feet{Item.State->Joints.LeftFoot, Item.State->Joints.RightFoot};
    if (Feet[0] < 0 || Feet[1] < 0 || std::cmp_greater_equal(std::max(Feet[0], Feet[1]), ModelMatrices.size())) {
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
            Item.State->LocalNotifies.push_back(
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
    const core::Vec3 Travel = To.PositionM - From.PositionM;
    const f32 FromCos = std::cos(From.YawRad);
    const f32 FromSin = std::sin(From.YawRad);
    const f32 Side = (FromCos * Travel.x - FromSin * Travel.z) * StrideScale;
    const f32 Ahead = (FromSin * Travel.x + FromCos * Travel.z) * StrideScale;
    return core::Vec2{
        std::cos(ShownYawRad) * Side + std::sin(ShownYawRad) * Ahead,
        -std::sin(ShownYawRad) * Side + std::cos(ShownYawRad) * Ahead,
    };
}

[[nodiscard]] core::DVec2 GroundOf(const core::WorldPosition64& Position) noexcept {
    return core::DVec2{Position.X, Position.Z};
}

void UpdateMotionRootFollow(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    const f32 EntityYawRad = core::YawOf(Forward);
    const core::DVec2 EntityPositionM = GroundOf(Item.EntityWorldPosition);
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
        const f32 PreviousTimeSec = std::max(0.0f, Motion.ClipTimeSec - PlaybackDeltaSec * Playing.Variant.TimeScale);
        const MotionRoot From = SampleMotionRoot(Database, Playing.SourceIndex, PreviousTimeSec);
        const MotionRoot To = SampleMotionRoot(Database, Playing.SourceIndex, Motion.ClipTimeSec);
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
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    if (!Motion.HasRootFollow || Item.MotionSettings == nullptr) {
        return;
    }
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    Motion.RootOffsetM *= std::exp2(-PlaybackDeltaSec / std::max(1e-3f, Settings.RootFollowHalfLifeSec));
    Motion.RootYawOffsetRad *= std::exp2(-PlaybackDeltaSec / std::max(1e-3f, Settings.RootYawFollowHalfLifeSec));
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    Motion.PreviousEntityPositionM = GroundOf(Item.EntityWorldPosition);
    Motion.PreviousEntityYawRad = core::YawOf(Forward);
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
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    const core::DVec2 CapsuleM = GroundOf(Item.EntityWorldPosition);
    const MotionTrajectoryQuery& Predicted = Item.Carried->Trajectory.Path;
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        const core::Vec3 World =
            Item.EntityWorldRotation * core::Vec3{Predicted.PositionsM[Point].x, 0.0f, Predicted.PositionsM[Point].y};
        Motion.PredictedPathWorldM[Point] = CapsuleM + core::DVec2{World.x, World.z};
    }
    const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
    const core::DVec2 ShownM = Motion.HasRootFollow ? CapsuleM + core::DVec2{Motion.RootOffsetM} : CapsuleM;
    const f32 ShownYawRad = core::YawOf(Item.EntityWorldRotation * core::Axis::Forward) +
        (Motion.HasRootFollow ? Motion.RootYawOffsetRad : 0.0f);
    const MotionRoot From = SampleMotionRoot(Database, Playing.SourceIndex, Motion.ClipTimeSec);
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        const f32 AheadSec = MotionTrajectoryTimesSec[Point] * Playing.Variant.TimeScale;
        const MotionRoot To = SampleMotionRoot(Database, Playing.SourceIndex, Motion.ClipTimeSec + AheadSec);
        Motion.PlayingPathWorldM[Point] =
            ShownM + core::DVec2{ClipTravelShown(From, To, ShownYawRad, Playing.Variant.StrideScale())};
    }
}

void RecordShownRoot(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    core::DVec2 PositionM = GroundOf(Item.EntityWorldPosition);
    f32 YawRad = core::YawOf(Forward);
    if (Motion.HasRootFollow) {
        PositionM += core::DVec2{Motion.RootOffsetM};
        YawRad += Motion.RootYawOffsetRad;
    }
    RecordMotionRootHistory(Motion.History, PositionM, YawRad, PlaybackDeltaSec);
}

void SeeTrajectoryFromShownRoot(const EvaluationWorkItem& Item, MotionTrajectoryQuery& Trajectory) {
    const MotionMatchingState& Motion = Item.Carried->MotionMatching;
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

void ReportMotionTurn(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    const MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    if (PlaybackDeltaSec <= 0.0f || Motion.ClipIndex < 0) {
        return;
    }
    const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
    const f32 PreviousTimeSec = std::max(0.0f, Motion.ClipTimeSec - PlaybackDeltaSec * Playing.Variant.TimeScale);
    const MotionRoot From = SampleMotionRoot(Database, Playing.SourceIndex, PreviousTimeSec);
    const MotionRoot To = SampleMotionRoot(Database, Playing.SourceIndex, Motion.ClipTimeSec);
    RootMotionDelta& Pending = Item.Carried->PendingRootMotion;
    Pending.TurnActive = true;
    Pending.TurnYawDeltaRad += core::WrapSignedRad(To.YawRad - From.YawRad);
}

}  // namespace

namespace {

constexpr f32 ClipProbeRateHz = 60.0f;

bool HasGroundedMotionDatabase(const EvaluationWorkItem& Item) noexcept {
    return Item.GraphPlayer != nullptr && Item.Graph != nullptr &&
        Item.Carried->ActiveState == LocomotionAnimationState::Grounded && Item.MotionDatabasePtr &&
        !Item.MotionDatabasePtr->IsEmpty() && Item.MotionSettings != nullptr;
}

}  // namespace

bool UsesMotionMatching(const EvaluationWorkItem& Item) noexcept {
    return Item.AnimatedPose && HasGroundedMotionDatabase(Item);
}

void PredictLocomotionTrajectory(EvaluationWorkItem& Item) {
    LocomotionTrajectoryState& Trajectory = Item.Carried->Trajectory;
    Trajectory.Predicted = UsesMotionMatching(Item);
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
    const auto& Joints = Item.State->Joints;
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
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    return MeasureFootPose(Item, TransitionSourcePose(Run, *Item.MeshRun), Run.PreviousLocalPoses, DeltaSec, Scratch);
}

std::optional<MotionShownPose> MeasureShownMotionPose(const EvaluationWorkItem& Item, f32 DeltaSec) {
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    const std::vector<JointLocalTransform>& Pose = TransitionSourcePose(Run, *Item.MeshRun);
    if (Pose.empty() || Run.PreviousLocalPoses.size() != Pose.size() || DeltaSec <= 0.0f) {
        return std::nullopt;
    }
    AnimationWorkerScratch& Scratch = WorkerScratch();
    const std::array<core::Mat4, 3> Previous = MeasureFeatureJoints(Item, Run.PreviousLocalPoses, Scratch);
    const std::array<core::Mat4, 3> Now = MeasureFeatureJoints(Item, Pose, Scratch);
    const core::Vec2 VelocityMps = Item.Input->LocalMoveVelocityXzMps;
    const core::Vec3 TravelM = core::Vec3{VelocityMps.x, 0.0f, VelocityMps.y} * DeltaSec;
    return MotionShownPose{
        .HipsModel = Now[0],
        .LeftFootM = core::Vec3{Now[1][3]},
        .RightFootM = core::Vec3{Now[2][3]},
        .PreviousHipsM = core::Vec3{Previous[0][3]} - TravelM,
        .PreviousLeftFootM = core::Vec3{Previous[1][3]} - TravelM,
        .PreviousRightFootM = core::Vec3{Previous[2][3]} - TravelM,
        .DeltaSec = DeltaSec,
    };
}

void ForgetMotionAfterTeleport(MotionMatchingState& Motion, u32 TeleportSerial) {
    if (Motion.TeleportSerial == TeleportSerial) {
        return;
    }
    Motion.TeleportSerial = TeleportSerial;
    Motion.Active = false;
    Motion.History = MotionRootHistory{};
    Motion.HasRootFollow = false;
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
    const f32 TimeScale = Database.Clips[static_cast<usize>(Motion.ClipIndex)].Variant.TimeScale;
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
    std::vector<u8>& ExcludedSources
) {
    MotionGaitQuery Gait{};
    Gait.MinRemainingSec = Settings.MinRemainingSec;
    if (Settings.GaitMismatchCost > 0.0f) {
        Gait.Running = SpeedAtTrajectoryEnd(Trajectory) > Settings.RunSpeedMps;
        Gait.MismatchCost = Settings.GaitMismatchCost;
        Gait.RunSpeedMps = Settings.GaitFromSpeed ? Settings.RunSpeedMps : 0.0f;
        Gait.FlightAlsoRuns = Settings.GaitFlightAlsoRuns;
    }
    if (Settings.PhaseMismatchCost > 0.0f) {
        Gait.Phase = WantedMotionPhase(Trajectory, Settings.Phases);
        Gait.PhaseMismatchCost = Settings.PhaseMismatchCost;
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
    return Gait;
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
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    const usize NoFrame = Database.Frames.size();
    const std::optional<MotionShownPose> Shown =
        Playing.Frame >= 0 ? std::nullopt : MeasureShownMotionPose(Item, Item.PlaybackDeltaSec);
    std::array<f32, MotionFeatureCount> Query{};
    BuildMotionQuery(
        Database,
        Playing.Frame >= 0 ? static_cast<usize>(Playing.Frame) : NoFrame,
        Shown.has_value() ? &*Shown : nullptr,
        Trajectory,
        Query
    );
    const MotionGaitQuery Gait =
        DescribeWantedGait(*Item.MotionSettings, Trajectory, WorkerScratch().ExcludedMotionSources);
    const f32 PlayingCost = Playing.CanGoOn()
        ? MotionFrameCost(Database, Query, static_cast<usize>(Playing.Frame), Gait)
        : std::numeric_limits<f32>::infinity();
    const MotionSearchResult Best = SearchMotionDatabase(
        Database,
        Query,
        Playing.HasClip ? Motion.ClipIndex : -1,
        Motion.ClipTimeSec,
        IgnoreNearPlayingSec,
        Gait
    );
    const auto Breakdown = [&](usize Frame) {
        return MotionFrameCostBreakdown(Database, Query, Frame, Gait);
    };
    Motion.SinceSearchSec = 0.0f;
    Motion.LastQuery = Trajectory;
    Motion.LastCost = std::isfinite(PlayingCost) ? PlayingCost : Best.Cost;
    Motion.CurrentBreakdown = Breakdown(Playing.CanGoOn() ? static_cast<usize>(Playing.Frame) : NoFrame);
    Motion.BestBreakdown = Breakdown(Best.FrameIndex >= 0 ? static_cast<usize>(Best.FrameIndex) : NoFrame);
    if (Best.FrameIndex >= 0 && Best.Cost < PlayingCost - Item.MotionSettings->MinCostImprovement) {
        JumpToMotionFrame(Motion, Database.Frames[static_cast<usize>(Best.FrameIndex)], Playing.HasClip);
        Motion.LastCost = Best.Cost;
        return Best.FrameIndex;
    }
    return Playing.Frame;
}

}  // namespace

void SearchMotionMatching(EvaluationWorkItem& Item) {
    if (!UsesMotionMatching(Item) || Item.Carried->MotionMatching.SteadyGaitBlend) {
        return;
    }
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    Motion.JumpPending = false;
    ForgetMotionAfterTeleport(Motion, Item.EntityTeleportSerial);
    MotionTrajectoryQuery Trajectory = Item.Carried->Trajectory.Path;
    SeeTrajectoryFromShownRoot(Item, Trajectory);
    if (Settings.Weights.PastTrajectoryWeight > 0.0f) {
        ReadMotionRootHistory(Motion.History, Trajectory);
    }
    const PlayingMotion Playing = AdvanceMotionClip(Motion, *Item.MotionDatabasePtr, Item.PlaybackDeltaSec);
    const bool SearchDue = !Playing.CanGoOn() || Motion.SinceSearchSec >= Settings.SearchIntervalSec;
    Motion.CurrentFrame = SearchDue ? SearchBetterMotionFrame(Item, Trajectory, Playing) : Playing.Frame;
}

namespace {

void SampleMotionMatchingPose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    AnimatorRuntimeComponent& Run = *Item.Carried;
    MotionMatchingState& Motion = Run.MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    if (Motion.JumpPending && Motion.JumpFromValid && Motion.ClipIndex >= 0 && !Item.MeshRun->LocalPoses.empty() &&
        PlaybackDeltaSec > 0.0f) {
        const f32 FromTimeScale = Database.Clips[static_cast<usize>(Motion.JumpFromClipIndex)].Variant.TimeScale;
        const MotionDatabaseFrame Target{
            .ClipIndex = static_cast<u32>(Motion.ClipIndex),
            .TimeSec = Motion.ClipTimeSec,
        };
        SampleMotionMatchingClip(
            Item,
            static_cast<usize>(Motion.JumpFromClipIndex),
            Motion.JumpFromTimeSec,
            Scratch.PoseA,
            Scratch
        );
        SampleMotionMatchingClip(
            Item,
            static_cast<usize>(Motion.JumpFromClipIndex),
            std::max(0.0f, Motion.JumpFromTimeSec - PlaybackDeltaSec * FromTimeScale),
            Scratch.PoseB,
            Scratch
        );
        Scratch.TransitionSource = TransitionSourcePose(Run, *Item.MeshRun);
        StepPoseBack(Scratch.PoseA, Scratch.PoseB, Scratch.TransitionSource, Scratch.TransitionSourcePrevious);
        SampleMotionMatchingClip(Item, Target.ClipIndex, Target.TimeSec, Scratch.TransitionClipNow, Scratch);
        const f32 TargetTimeScale = Database.Clips[Target.ClipIndex].Variant.TimeScale;
        SampleMotionMatchingClip(
            Item,
            Target.ClipIndex,
            std::max(0.0f, Target.TimeSec - PlaybackDeltaSec * TargetTimeScale),
            Scratch.TransitionClipPrevious,
            Scratch
        );
        Item.PendingClipTransition = true;
    }
    Motion.JumpPending = false;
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
    ReportMotionTurn(Item, PlaybackDeltaSec);
    EmitMotionMatchingFootsteps(Item, Scratch.SourceModelMatrices, PlaybackDeltaSec);
    UpdateMotionRootFollow(Item, PlaybackDeltaSec);
    RecordShownRoot(Item, PlaybackDeltaSec);
    RecordDebugPaths(Item);
    const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
    Item.State->LastActiveClipPath = Database.ClipPaths[Playing.SourceIndex];
    if (CurrentFrame >= 0) {
        const std::span<const f32> Row = Database.Row(static_cast<usize>(CurrentFrame));
        const usize X = MotionFeatureHipsVelocityOffset;
        const usize Z = MotionFeatureHipsVelocityOffset + 2;
        const f32 FeatureSpeedMps = std::hypot(
            Row[X] * Database.Scale[X] + Database.Offset[X],
            Row[Z] * Database.Scale[Z] + Database.Offset[Z]
        );
        Item.Carried->PoseOutput.ClipSpeedMps =
            Item.HasRootOffset ? 0.0f : FeatureSpeedMps / Playing.Variant.StrideScale();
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

MotionRoot SampleTurnAroundClip(
    const EvaluationWorkItem& Item,
    usize ClipIndex,
    f32 TimeSec,
    f32 FacingYawRad,
    std::vector<JointLocalTransform>& OutPose,
    AnimationWorkerScratch& Scratch
) {
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;
    const i32 Hips = Item.State->Joints.Hips;
    SampleResolvedClip(Skeleton, Item.TurnAroundClips[ClipIndex], TimeSec, false, OutPose, Scratch, nullptr);
    ComputeModelMatrices(Skeleton, OutPose, Scratch.SourceModelMatrices);
    MotionRoot Root =
        ComputeMotionRoot(Scratch.SourceModelMatrices[static_cast<usize>(Hips)], BindModelRotation(Skeleton, Hips));
    const MotionRoot ClipRoot = Root;
    Root.YawRad -= FacingYawRad;
    RemoveMotionRoot(Skeleton, Hips, Root, Scratch.SourceModelMatrices, OutPose);
    return ClipRoot;
}

struct TurnClipRange {
    usize First = 0;
    usize End = 0;
};

[[nodiscard]] TurnClipRange FindMovingTurnClips(const EvaluationWorkItem& Item) {
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    const usize RunEnd = Settings.Clips.size() + Settings.RunClips.size();
    const bool Running = !Settings.RunClips.empty() && Item.Input->LocomotionSpeedMps >= Settings.RunSpeedMps;
    return Running ? TurnClipRange{.First = Settings.Clips.size(), .End = RunEnd}
                   : TurnClipRange{.First = 0, .End = Settings.Clips.size()};
}

// The standing clip whose own turn is the nearest to the asked one.
[[nodiscard]] TurnClipRange FindStandingTurnClip(const EvaluationWorkItem& Item, f32 TurnRad) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    const f32 Sign = TurnRad >= 0.0f ? 1.0f : -1.0f;
    f32 BestErrorRad = std::numeric_limits<f32>::infinity();
    TurnClipRange Best{};
    for (usize Index = Settings.Clips.size() + Settings.RunClips.size(); Index < Item.TurnAroundClips.size(); ++Index) {
        const f32 ClipSec = Item.TurnAroundClips[Index].Clip->DurationSec;
        const f32 StartYaw = SampleTurnAroundClip(Item, Index, 0.0f, 0.0f, Scratch.PoseA, Scratch).YawRad;
        const f32 MiddleYaw = SampleTurnAroundClip(Item, Index, ClipSec * 0.5f, 0.0f, Scratch.PoseA, Scratch).YawRad;
        const f32 EndYaw = SampleTurnAroundClip(Item, Index, ClipSec, 0.0f, Scratch.PoseA, Scratch).YawRad;
        if (core::WrapSignedRad(MiddleYaw - StartYaw) * Sign <= 0.0f) {
            continue;
        }
        const f32 ErrorRad = std::abs(ContinuousTurnRad(EndYaw, StartYaw, Sign) - TurnRad);
        if (ErrorRad < BestErrorRad) {
            BestErrorRad = ErrorRad;
            Best = TurnClipRange{.First = Index, .End = Index + 1};
        }
    }
    return Best;
}

void StartTurnAround(EvaluationWorkItem& Item, const TurnClipRange& Clips, f32 TurnRad, f32 PlaybackDeltaSec) {
    constexpr f32 EntryStepSec = 1.0f / 30.0f;
    AnimationWorkerScratch& Scratch = WorkerScratch();
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const f32 Sign = TurnRad >= 0.0f ? 1.0f : -1.0f;
    const FootPoseFeature Shown = MeasureShownFootPose(Item, PlaybackDeltaSec, Scratch);
    f32 BestDistanceM = std::numeric_limits<f32>::infinity();
    TurnAroundState Best{};
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    for (usize ClipIndex = Clips.First; ClipIndex < Clips.End; ++ClipIndex) {
        const f32 ClipSec = Item.TurnAroundClips[ClipIndex].Clip->DurationSec;
        const f32 StartYaw = SampleTurnAroundClip(Item, ClipIndex, 0.0f, 0.0f, Scratch.PoseA, Scratch).YawRad;
        const f32 MiddleYaw =
            SampleTurnAroundClip(Item, ClipIndex, ClipSec * 0.5f, 0.0f, Scratch.PoseA, Scratch).YawRad;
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
                    .StartTimeSec = TimeSec,
                };
            }
        }
    }
    if (Best.Active) {
        const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
        Best.StartYawRad = core::YawOf(Forward);
        Best.TurnYawRad = TurnRad;
        Best.DurationSec = Settings.DurationSec;
        Run.TurnAround = Best;
    }
}

// False once a reloaded graph has other clips at the turn's index.
[[nodiscard]] bool PlaysOwnTurnClip(const EvaluationWorkItem& Item) {
    const TurnAroundState& Turn = Item.Carried->TurnAround;
    const usize FirstStanding = Item.Graph->TurnAround.Clips.size() + Item.Graph->TurnAround.RunClips.size();
    if (Turn.Standing) {
        return std::cmp_greater_equal(Turn.ClipIndex, FirstStanding) &&
            std::cmp_less(Turn.ClipIndex, Item.TurnAroundClips.size());
    }
    return std::cmp_less(Turn.ClipIndex, FirstStanding);
}

[[nodiscard]] core::Vec2 RotatedByYaw(const core::Vec2& Direction, f32 YawRad) {
    const core::Vec3 Turned = glm::angleAxis(YawRad, core::Axis::Up) * core::Vec3{Direction.x, 0.0f, Direction.y};
    return core::Vec2{Turned.x, Turned.z};
}

[[nodiscard]] bool LooksAroundStanding(const EvaluationWorkItem& Item) {
    constexpr f32 StandingSpeedMps = 0.1f;
    return Item.Input->LocalFacingYawRad.has_value() && !Item.Input->Crouching &&
        glm::length(Item.Input->LocalMoveInput) <= 0.05f && Item.Input->LocomotionSpeedMps < StandingSpeedMps;
}

// People do not sidestep at a run: the hips turn toward the move (or away from it, backward), the torso stays.
[[nodiscard]] f32 RunningHipsTurnRad(const EvaluationWorkItem& Item) {
    constexpr f32 BackwardFromRad = 1.75f;
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    const core::Vec2& VelocityMps = Item.Input->LocalMoveVelocityXzMps;
    const f32 SpeedMps = glm::length(VelocityMps);
    if (!Item.Input->LocalFacingYawRad.has_value() || SpeedMps <= Settings.RunningHipsStartSpeedMps) {
        return 0.0f;
    }
    const f32 MoveYawRad = core::YawOfXz(VelocityMps);
    const f32 HipsYawRad = std::abs(MoveYawRad) <= BackwardFromRad
        ? MoveYawRad
        : core::WrapSignedRad(MoveYawRad + std::numbers::pi_v<f32>);
    const f32 MaxRad = core::ToRadians(Settings.RunningHipsMaxTurnDeg).Value;
    return std::clamp(HipsYawRad, -MaxRad, MaxRad) *
        glm::smoothstep(Settings.RunningHipsStartSpeedMps, Settings.RunningHipsFullSpeedMps, SpeedMps);
}

// Turns the hips after the asked facing in steps; between them the feet stand and only the torso follows.
// Returns whether the pose source changed.
bool UpdateStandingTurn(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    TurnAroundState& Turn = Run.TurnAround;
    const f32 EntityYawRad = core::YawOf(Item.EntityWorldRotation * core::Axis::Forward);
    if (!LooksAroundStanding(Item)) {
        const f32 GoalYawRad = EntityYawRad + RunningHipsTurnRad(Item);
        if (!Run.Stance.Held) {
            Run.Stance = StanceState{.Held = GoalYawRad != EntityYawRad, .YawRad = EntityYawRad};
        }
        Run.Stance.Stepped = false;
        Run.Stance.YawRad = GoalYawRad +
            core::WrapSignedRad(Run.Stance.YawRad - GoalYawRad) *
                std::exp2(-PlaybackDeltaSec / Settings.StandingReturnHalfLifeSec);
        const bool WasTurning = Turn.Active && Turn.Standing;
        if (WasTurning) {
            Turn = TurnAroundState{};
        }
        return WasTurning;
    }
    if (!Run.Stance.Held) {
        Run.Stance = StanceState{.Held = true, .YawRad = EntityYawRad};
    }
    const f32 GoalYawRad = EntityYawRad + Item.Input->LocalFacingYawRad.value_or(core::Radians{0.0f}).Value;
    if (Turn.Active) {
        const f32 StepRad = glm::radians(Settings.StandingFollowDegPerSec) * PlaybackDeltaSec;
        const f32 GoalErrorRad = core::WrapSignedRad(GoalYawRad - Turn.StartYawRad - Turn.TurnYawRad);
        Turn.TurnYawRad += std::clamp(GoalErrorRad, -StepRad, StepRad);
        if (Turn.ElapsedSec < Turn.DurationSec) {
            return false;
        }
        Run.Stance.YawRad = Turn.StartYawRad + Turn.TurnYawRad;
        Run.Stance.Stepped = true;
        Turn = TurnAroundState{};
        return true;
    }
    const f32 TurnRad = core::WrapSignedRad(GoalYawRad - Run.Stance.YawRad);
    if (std::abs(TurnRad) < core::ToRadians(Settings.StandingMinAngleDeg).Value) {
        return false;
    }
    StartTurnAround(Item, FindStandingTurnClip(Item, TurnRad), TurnRad, PlaybackDeltaSec);
    if (Turn.Active) {
        const f32 ClipSec = Item.TurnAroundClips[static_cast<usize>(Turn.ClipIndex)].Clip->DurationSec;
        Turn.Standing = true;
        Turn.StartYawRad = Run.Stance.YawRad;
        Turn.DurationSec = (ClipSec - Turn.StartTimeSec) / Settings.StandingPlaybackScale;
    }
    return Turn.Active;
}

[[nodiscard]] f32 StanceOffsetRad(const EvaluationWorkItem& Item) {
    const StanceState& Stance = Item.Carried->Stance;
    return Stance.Held
        ? core::WrapSignedRad(Stance.YawRad - core::YawOf(Item.EntityWorldRotation * core::Axis::Forward))
        : 0.0f;
}

void ApplyStanceYaw(EvaluationWorkItem& Item) {
    constexpr f32 OnCapsuleRad = 1e-3f;
    StanceState& Stance = Item.Carried->Stance;
    if (!Stance.Held) {
        return;
    }
    const f32 OffsetRad = StanceOffsetRad(Item);
    if (std::abs(OffsetRad) < OnCapsuleRad && !LooksAroundStanding(Item)) {
        Stance = StanceState{};
        return;
    }
    Item.HasRootOffset = true;
    Item.RootYawOffsetRad = OffsetRad;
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
        Previous.Rotation =
            core::SafeNormalizeQuat(Before[Joint].Rotation * glm::inverse(Now[Joint].Rotation) * Shown[Joint].Rotation);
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

AirPoseSample SampleAirPose(
    f32 SinceAirStartSec,
    f32 AirBlendSec,
    f32 VerticalSpeedMps,
    f32 AirRiseSpeedMps,
    f32 AirFallSpeedMps
) noexcept {
    return {
        .Weight = std::clamp(SinceAirStartSec / AirBlendSec, 0.0f, 1.0f),
        .ClipShare = std::clamp((AirRiseSpeedMps - VerticalSpeedMps) / (AirRiseSpeedMps + AirFallSpeedMps), 0.0f, 1.0f),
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
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    const LocomotionAdjustmentState& Motion = Item.Carried->Locomotion;
    if (!Item.AirStateClip.Clip || !Motion.HasPreviousEntity) {
        return;
    }
    const f32 VerticalSpeedMps = Item.EffectiveDeltaSec > 0.0f
        ? static_cast<f32>(Item.EntityWorldPosition.OffsetFrom(Motion.PreviousEntityWorld).y) / Item.EffectiveDeltaSec
        : Motion.PreviousVelocityMps.y;
    const AirPoseSample Air = SampleAirPose(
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
        Air.ClipShare * Item.AirStateClip.Clip->DurationSec,
        false,
        Scratch.PoseA,
        Scratch,
        nullptr
    );
    BlendLocalPoses(Item.MeshRun->LocalPoses, Scratch.PoseA, Air.Weight, Scratch.PoseB);
    Item.MeshRun->LocalPoses.swap(Scratch.PoseB);
}

void BlendLandPose(EvaluationWorkItem& Item) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const ResolvedClipRef& Clip =
        Run.LandingMovingClip >= 0 && std::cmp_less(Run.LandingMovingClip, Item.MovingLandClips.size())
        ? Item.MovingLandClips[static_cast<usize>(Run.LandingMovingClip)]
        : Item.LandClip;
    const std::optional<f32> Weight = Clip.Clip && Run.ActiveState == LocomotionAnimationState::Grounded
        ? LandPoseWeight(Run.LandingTimeSec, Clip.Clip->DurationSec, Item.LandingSettings->LandBlendOutSec)
        : std::nullopt;
    if (!Weight) {
        Run.LandingTimeSec = -1.0f;
        Item.State->LastLandingClipPath.clear();
        return;
    }
    Item.State->LastLandingClipPath = Clip.Clip->LogicalPath;
    AnimationWorkerScratch& Scratch = WorkerScratch();
    SampleResolvedClip(*Item.Skeleton, Clip, Run.LandingTimeSec, false, Scratch.PoseA, Scratch, nullptr);
    BlendLocalPoses(Item.MeshRun->LocalPoses, Scratch.PoseA, *Weight, Item.MeshRun->LocalPoses);
}

f32 StateStartSec(const EvaluationWorkItem& Item) {
    const LocomotionAdjustmentState& Motion = Item.Carried->Locomotion;
    const bool Falling =
        Motion.HasPreviousEntity && Item.EntityWorldPosition.OffsetFrom(Motion.PreviousEntityWorld).y < -1e-3f;
    return Falling ? Item.StateSettings->FallStartSec : 0.0f;
}

i32 ChooseMovingStateClip(const EvaluationWorkItem& Item, f32 StartSec, f32 PlaybackDeltaSec) {
    constexpr f32 StepSec = 1.0f / ClipProbeRateHz;
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    const auto& Joints = Item.State->Joints;
    const usize JointCount = Item.Skeleton->Joints.size();
    if (Item.Input->LocomotionSpeedMps < Item.StateSettings->MovingSpeedMps || Joints.Hips < 0 || Joints.LeftFoot < 0 ||
        Joints.RightFoot < 0 || TransitionSourcePose(Run, *Item.MeshRun).size() != JointCount ||
        Run.PreviousLocalPoses.size() != JointCount) {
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

core::Vec2 BlendSpaceVelocity(const LocomotionInputRuntimeComponent& Input) {
    const core::Vec2& VelocityMps = Input.LocalMoveVelocityXzMps;
    if (glm::dot(VelocityMps, VelocityMps) <= 1e-4f && Input.LocomotionSpeedMps > 0.02f) {
        return core::YawForwardXz(0.0f) * Input.LocomotionSpeedMps;
    }
    const bool TurnsTowardMove = !Input.LocalFacingYawRad.has_value() && glm::length(Input.LocalMoveInput) > 0.05f;
    return TurnsTowardMove ? core::YawForwardXz(0.0f) * glm::length(VelocityMps) : VelocityMps;
}

f32 WantedTurnRad(const LocomotionInputRuntimeComponent& Input) {
    return Input.LocalFacingYawRad.has_value() ? Input.LocalFacingYawRad->Value
                                               : RemainingTurnRad(Input.LocalMoveInput);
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
    const f32 TurnRad = WantedTurnRad(*Item.Input);
    if (std::abs(TurnRad) <= core::ToRadians(Item.Graph->FirstStepTurnDeg).Value) {
        return true;
    }
    const usize FootOnTurnSide = TurnRad > 0.0f ? 0u : 1u;
    return glm::dot(Feet.VelocitiesMps[FootOnTurnSide], core::Axis::Forward) >
        glm::dot(Feet.VelocitiesMps[1u - FootOnTurnSide], core::Axis::Forward);
}

}  // namespace

void MatchPhaseToShownPose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec, bool Standing) {
    constexpr i32 PhaseSteps = 24;
    AnimationWorkerScratch& Scratch = WorkerScratch();
    const std::vector<f32>& Weights = Item.Carried->BlendWeights;
    const EvaluateSampleInput* Matched = Weights.empty() || Standing
        ? FindClosestMovingClip(Item.GraphSamples2D, BlendSpaceVelocity(*Item.Input))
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
            Item.Carried->NormalizedPhase = Phase;
        }
    }
}

namespace {

void MatchFirstStep(EvaluationWorkItem& Item, const core::Vec2& VelocityMps, f32 PlaybackDeltaSec) {
    constexpr f32 StartSpeedMps = 0.05f;
    constexpr f32 StandingWeight = 0.001f;
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    const auto& Joints = Item.State->Joints;
    const usize JointCount = Item.Skeleton->Joints.size();
    if (PlaybackDeltaSec <= 0.0f || glm::length(VelocityMps) < StartSpeedMps ||
        Run.BlendWeights.size() != Item.GraphSamples2D.size() || Joints.Hips < 0 || Joints.LeftFoot < 0 ||
        Joints.RightFoot < 0 || TransitionSourcePose(Run, *Item.MeshRun).size() != JointCount ||
        Run.PreviousLocalPoses.size() != JointCount) {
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

void UpdateGroundedSource(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    MotionMatchingState& Motion = Run.MotionMatching;
    const usize JointCount = Item.Skeleton->Joints.size();
    const bool Hybrid = HasGroundedMotionDatabase(Item) && Item.MotionSettings->SteadyGaitBlend &&
        !Item.GraphSamples2D.empty() && Item.MeshRun->LocalPoses.size() == JointCount &&
        Run.PreviousLocalPoses.size() == JointCount;
    if (!Hybrid) {
        Motion.SteadyGaitBlend = false;
        Motion.SteadyGaitSec = 0.0f;
        return;
    }
    if (PlaybackDeltaSec <= 0.0f || !Run.Trajectory.Predicted || Run.PendingInertialization) {
        return;
    }
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const bool RootOnCapsule = !Motion.HasRootFollow ||
        (glm::length(Motion.RootOffsetM) <= Settings.SteadyGaitRootOffsetM &&
         std::abs(Motion.RootYawOffsetRad) <= glm::radians(Settings.SteadyGaitTurnDeg) * 0.5f);
    const bool Steady =
        HasNoGaitChangeAhead(Run.Trajectory.Path, glm::radians(Settings.SteadyGaitTurnDeg), Settings.Phases) &&
        RootOnCapsule;
    Motion.SteadyGaitSec = Steady ? Motion.SteadyGaitSec + PlaybackDeltaSec : 0.0f;
    const bool WantBlend = Motion.SteadyGaitBlend ? Steady : Motion.SteadyGaitSec >= Settings.SteadyGaitHoldSec;
    if (WantBlend == Motion.SteadyGaitBlend) {
        return;
    }
    Run.FrozenTransitionPose = TransitionSourcePose(Run, *Item.MeshRun);
    Run.PendingInertialization = true;
    ++Motion.SourceSwitchCount;
    Motion.SteadyGaitBlend = WantBlend;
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
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    const auto& Joints = Item.State->Joints;
    const bool PlaysGroundedGraph = Item.GraphPlayer != nullptr && Item.MotionDatabasePtr == nullptr &&
        Run.ActiveState == LocomotionAnimationState::Grounded && !Run.PendingInertialization;
    const bool HasClip = !Item.TurnAroundClips.empty() && PlaysOwnTurnClip(Item);
    const bool HasFeet = Joints.Hips >= 0 && Joints.LeftFoot >= 0 && Joints.RightFoot >= 0;
    const usize JointCount = Item.Skeleton->Joints.size();
    const bool HasPoses = Item.MeshRun->LocalPoses.size() == JointCount && Run.PreviousLocalPoses.size() == JointCount;
    return PlaysGroundedGraph && HasClip && HasFeet && HasPoses;
}

bool TurnsTowardMove(const EvaluationWorkItem& Item) {
    return glm::length(Item.Input->LocalMoveInput) > 0.05f && !Item.Input->LocalFacingYawRad.has_value();
}

bool IsTurnAroundOver(const EvaluationWorkItem& Item) {
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    const TurnAroundState& Turn = Item.Carried->TurnAround;
    const f32 WantedYawRad =
        core::YawOf(Item.EntityWorldRotation * core::Axis::Forward) + RemainingTurnRad(Item.Input->LocalMoveInput);
    const f32 GoalErrorRad = core::WrapSignedRad(WantedYawRad - Turn.StartYawRad - Turn.TurnYawRad);
    return !TurnsTowardMove(Item) || std::abs(GoalErrorRad) > core::ToRadians(Settings.CancelAngleDeg).Value ||
        Turn.ElapsedSec >= Settings.DurationSec;
}

bool WantsTurnAround(const EvaluationWorkItem& Item) {
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    const LocomotionInputRuntimeComponent& Input = *Item.Input;
    const bool Crouching = Item.Crouch != nullptr && Item.Crouch->Enabled && Input.Crouching;
    const bool MovesAgainstIntent = glm::dot(Input.LocalMoveVelocityXzMps, Input.LocalMoveInput) < 0.0f;
    return !Crouching && TurnsTowardMove(Item) && MovesAgainstIntent &&
        Input.LocomotionSpeedMps >= Settings.MinSpeedMps &&
        std::abs(RemainingTurnRad(Input.LocalMoveInput)) >= glm::radians(Settings.MinAngleDeg.Value);
}

}  // namespace

void UpdateTurnAround(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    if (!CanTurnAround(Item)) {
        Run.TurnAround = TurnAroundState{};
        Run.Stance = StanceState{};
        return;
    }
    if (PlaybackDeltaSec <= 0.0f) {
        return;
    }
    bool PoseJumps = false;
    Run.TurnAround.ElapsedSec += PlaybackDeltaSec;
    if (!Item.Graph->TurnAround.StandingClips.empty()) {
        PoseJumps = UpdateStandingTurn(Item, PlaybackDeltaSec);
    }
    if (Run.TurnAround.Active && !Run.TurnAround.Standing && IsTurnAroundOver(Item)) {
        Run.TurnAround = TurnAroundState{};
        MatchPhaseToShownPose(Item, PlaybackDeltaSec);
        PoseJumps = true;
    }
    if (!Run.TurnAround.Active && WantsTurnAround(Item)) {
        StartTurnAround(
            Item,
            FindMovingTurnClips(Item),
            RemainingTurnRad(Item.Input->LocalMoveInput),
            PlaybackDeltaSec
        );
        PoseJumps = PoseJumps || Run.TurnAround.Active;
    }
    if (PoseJumps) {
        Run.FrozenTransitionPose = TransitionSourcePose(Run, *Item.MeshRun);
        Run.PendingInertialization = true;
        Run.TurnAround.OwnsTransition = true;
        Run.MotionMatching.OwnsTransition = false;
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
    const auto& Joints = Item.State->Joints;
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
    const TurnAroundState& Turn = Item.Carried->TurnAround;
    if (!Turn.Active) {
        if (Turn.OwnsTransition) {
            Item.Carried->PoseOutput.ClipSpeedMps = std::lerp(
                Item.Input->LocomotionSpeedMps,
                Item.Carried->PoseOutput.ClipSpeedMps,
                glm::smoothstep(0.0f, Item.Graph->TurnAround.StrideReturnSec, Turn.ElapsedSec)
            );
        }
        return;
    }
    const auto ClipIndex = static_cast<usize>(Turn.ClipIndex);
    const f32 EndSec = Item.TurnAroundClips[ClipIndex].Clip->DurationSec;
    const f32 Fraction = std::clamp(Turn.ElapsedSec / Turn.DurationSec, 0.0f, 1.0f);
    const f32 TimeSec = Turn.StartTimeSec + (EndSec - Turn.StartTimeSec) * Fraction;
    const f32 Sign = Turn.TurnYawRad >= 0.0f ? 1.0f : -1.0f;
    const MotionRoot Start = SampleTurnAroundClip(Item, ClipIndex, Turn.StartTimeSec, 0.0f, Scratch.PoseA, Scratch);
    const MotionRoot End = SampleTurnAroundClip(Item, ClipIndex, EndSec, 0.0f, Scratch.PoseA, Scratch);
    const MotionRoot Now = SampleTurnAroundClip(Item, ClipIndex, TimeSec, 0.0f, Scratch.PoseA, Scratch);
    const f32 ClipTurnRad = ContinuousTurnRad(End.YawRad, Start.YawRad, Sign);
    const f32 Progress =
        ContinuousTurnRad(Now.YawRad, Start.YawRad, Sign) / (Sign * std::max(0.5f, Sign * ClipTurnRad));
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    f32 FacingYaw = Turn.StartYawRad + Turn.TurnYawRad * Progress - core::YawOf(Forward);
    if (Turn.Standing) {
        Item.Carried->Stance.YawRad = Turn.StartYawRad + Turn.TurnYawRad * Progress;
        FacingYaw = 0.0f;
        // The hips swing around the standing foot as in the clip, and end over the capsule.
        const core::Vec3 Swing = Now.PositionM - glm::mix(Start.PositionM, End.PositionM, Fraction);
        const f32 ClipToModelRad = Turn.StartYawRad - Start.YawRad - core::YawOf(Forward);
        Item.RootOffsetModelM = glm::angleAxis(ClipToModelRad, core::Axis::Up) * core::Vec3{Swing.x, 0.0f, Swing.z};
    }
    SampleTurnAroundClip(Item, ClipIndex, TimeSec, FacingYaw, Item.MeshRun->LocalPoses, Scratch);
    Item.Carried->PoseOutput.ClipContacts = FindClipContacts(Item, Item.TurnAroundClips[ClipIndex], TimeSec, Scratch);
    Item.Carried->PoseOutput.ClipSpeedMps = 0.0f;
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

// How much quicker the steps must come once the stride is at its longest, or the planted feet slide.
[[nodiscard]] f32 CadenceRatio(const EvaluationWorkItem& Item, f32 ClipSpeedMps) {
    if (Item.StrideWarping == nullptr || !Item.StrideWarping->Enabled || ClipSpeedMps <= 0.1f) {
        return 1.0f;
    }
    const f32 LongestStrideMps = ClipSpeedMps * std::max(1.0f, Item.StrideWarping->MaxStrideRatio);
    const f32 SpeedMps = glm::length(Item.Input->LocalMoveVelocityXzMps);
    return std::clamp(SpeedMps / LongestStrideMps, 1.0f, std::max(1.0f, Item.StrideWarping->MaxCadenceRatio));
}

void SendLocomotionNotifies(EvaluationWorkItem& Item, f32 PreviousPhase, f32 PlanarSpeedMps) {
    const f32 Phase = Item.Carried->NormalizedPhase;
    for (const AnimationNotifyTriggerDescription& Notify : Item.Graph->LocomotionNotifies) {
        if (PlanarSpeedMps >= Notify.MinSpeedMps &&
            DidPhaseCrossThreshold(PreviousPhase, Phase, Notify.NormalizedPhase)) {
            Item.State->LocalNotifies.push_back(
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
    const AnimatorRuntimeComponent& Run = *Item.Carried;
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
            SampleResolvedClip(*Item.Skeleton, Sample.Ref, TimeSec, true, Pose, Scratch, &Item.State->ClipMorphs);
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
    EntityAnimationCache& State = *Item.State;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    std::vector<f32>& Weights = WorkerScratch().BlendWeights;
    if (Run.MotionMatching.SteadyGaitBlend) {
        FadeMotionRootOffset(Item, PlaybackDeltaSec);
    }
    const f32 HipsYawRad = StanceOffsetRad(Item);
    const core::Vec2 QueryVelocity = RotatedByYaw(BlendSpaceVelocity(*Item.Input), -HipsYawRad);
    MatchFirstStep(Item, QueryVelocity, PlaybackDeltaSec);
    EvaluateBlendSpace2DWeights(Item.Graph->LocomotionSamples2D, QueryVelocity, Weights);
    const f32 Cadence = CadenceRatio(Item, glm::length(BlendedClipVelocity(Item, Weights)));
    SmoothBlendWeights(Item.Graph->BlendWeightHalfLifeSec, PlaybackDeltaSec, Run, Weights);
    State.LastBlendWeights2D = Weights;
    State.LastBlendClips2D.reserve(Item.Graph->LocomotionSamples2D.size());
    for (const BlendSpaceSample2D& Sample : Item.Graph->LocomotionSamples2D) {
        State.LastBlendClips2D.push_back(Sample.ClipPath.GetPath());
    }

    const core::Vec2 ClipVelocity = BlendedClipVelocity(Item, Weights);
    Run.PoseOutput.ClipSpeedMps = glm::length(ClipVelocity);
    if (Run.PoseOutput.ClipSpeedMps > 0.1f) {
        Run.PoseOutput.ClipDirection = RotatedByYaw(ClipVelocity / Run.PoseOutput.ClipSpeedMps, HipsYawRad);
    }

    const f32 PreviousPhase = Run.NormalizedPhase;
    const f32 CycleSec = BlendedCycleSec(Item, Weights) / Cadence;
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
    ApplyStanceYaw(Item);
}

[[nodiscard]] std::optional<RootMotionSpan> SampleActiveStatePose(EvaluationWorkItem& Item, f32 PlaybackDeltaSec) {
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    SampleResolvedClip(
        *Item.Skeleton,
        Item.ActiveStateClip,
        Run.StateLocalTimeSec,
        Item.StateSettings->Looping,
        Item.MeshRun->LocalPoses,
        WorkerScratch(),
        &Item.State->ClipMorphs
    );
    BlendAirPose(Item);
    if (!Item.ActiveStateClip.Clip) {
        return std::nullopt;
    }
    Item.State->LastActiveClipPath = Item.ActiveStateClip.Clip->LogicalPath;
    if (!Item.Animator->EnableRootMotion && !Item.StateSettings->ExtractRootMotion) {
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
    AnimatorRuntimeComponent& Run = *Item.Carried;
    if (Run.ActiveState != LocomotionAnimationState::Grounded) {
        FadeMotionRootOffset(Item, PlaybackDeltaSec);
        Run.MotionMatching.Active = false;
        Run.MotionMatching.History = MotionRootHistory{};
        Run.BlendWeights.clear();
        return SampleActiveStatePose(Item, PlaybackDeltaSec);
    }
    if (Item.MotionDatabasePtr && !Item.MotionDatabasePtr->IsEmpty() && Item.MotionSettings != nullptr &&
        !Run.MotionMatching.SteadyGaitBlend) {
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
