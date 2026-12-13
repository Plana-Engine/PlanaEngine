#include "AnimationEvaluation.h"

namespace plana::anim {

namespace {

// Samples a motion matching database clip and moves its root to the model origin facing forward (the capsule carries
// the travel).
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
    ComputeModelAndSkinningMatrices(
        Skeleton,
        OutPose,
        Scratch.SourceModelMatrices,
        Item.MeshRun->SkinningMatrices,
        Scratch.VisitState
    );
    const MotionRoot Root = SampleMotionRoot(*Item.MotionDatabasePtr, static_cast<u32>(Source), TimeSec);
    RemoveMotionRoot(Skeleton, Hips, Root, Scratch.SourceModelMatrices, OutPose);
}

// Capsule velocity, its extrapolated goal and the entity's turn rate, measured into the carried state.
MotionTrajectoryQuery PredictEntityTrajectory(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    LocomotionTrajectoryState& Motion = Item.Carried->Trajectory;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const core::Vec2 Velocity = Item.Input->LocalMoveVelocityMps;
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    const f32 YawRad = core::YawOf(Forward);
    core::Vec2 Acceleration{0.0f, 0.0f};
    if (Motion.HasPrevious && SafeDeltaSec > 1e-5f) {
        Acceleration = (Velocity - Motion.PreviousVelocityMps) / SafeDeltaSec;
        const f32 MeasuredRate = core::WrapSignedRad(YawRad - Motion.PreviousYawRad) / SafeDeltaSec;
        // Light smoothing: one tick of turn noise must not bend the whole predicted path.
        Motion.YawRateRadPerSec += (MeasuredRate - Motion.YawRateRadPerSec) * std::min(1.0f, SafeDeltaSec * 20.0f);
    }
    if (SafeDeltaSec > 0.0f || !Motion.HasPrevious) {
        Motion.PreviousVelocityMps = Velocity;
        Motion.PreviousYawRad = YawRad;
        Motion.HasPrevious = true;
    }
    core::Vec2 Goal = Velocity + Acceleration * Settings.AccelerationLookaheadSec;
    const core::Vec2 Intent = Item.Input->LocalMoveInput;
    const f32 IntentLength = glm::length(Intent);
    if (Settings.PredictFromIntent && IntentLength > 0.1f) {
        // Head where the input points (at the speed the capsule is reaching for), not along the current velocity.
        Goal = Intent / IntentLength * std::max(glm::length(Velocity), glm::length(Goal));
    } else if (Settings.PredictFromIntent) {
        Goal = core::Vec2{0.0f, 0.0f};
    }
    const core::GroundMoveLimits& Limits = Item.Input->LocalMoveLimits;
    if (Settings.PredictFromIntent && Limits.AccelerationMps2 > 0.0f) {
        return PredictGroundTrajectory(Velocity, Intent, glm::length(Goal), Limits);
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

// Motion matching has no cycle phase: a footstep is the other foot becoming the lower one, which fires
// the graph's locomotion_notifies marked with that foot. ModelMatrices is the pose just sampled.
void EmitMotionMatchingFootsteps(
    EvaluationWorkItem& Item,
    std::span<const core::Mat4> ModelMatrices,
    f32 SafeDeltaSec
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
    if (SafeDeltaSec <= 0.0f || Item.Graph == nullptr) {
        return;
    }
    const AnimationNotifyFoot Foot = Lower == 0 ? AnimationNotifyFoot::Left : AnimationNotifyFoot::Right;
    const f32 SpeedMps = glm::length(Item.Input->LocalMoveVelocityMps);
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

// The playing clip's root travel from From to To (world [x, z]) for a root shown facing ShownYawRad: the travel in the
// clip root's own frame at From, turned to the shown facing and scaled to the variant's stride.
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

// Root follow: moves the shown root by the playing clip's own root motion over this tick, takes off the capsule's
// motion, and eases what is left back toward the capsule (clamped). Writes the offset Item applies after blending.
void UpdateMotionRootFollow(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    const f32 EntityYawRad = core::YawOf(Forward);
    const core::Vec2 EntityPositionM{
        static_cast<f32>(Item.EntityWorldPosition.X),
        static_cast<f32>(Item.EntityWorldPosition.Z),
    };
    if (Settings.RootFollowHalfLifeSec <= 0.0f || Motion.ClipIndex < 0) {
        Motion.HasRootFollow = false;
        return;
    }
    if (!Motion.HasRootFollow) {
        Motion.HasRootFollow = true;
        Motion.RootOffsetM = core::Vec2{0.0f, 0.0f};
        Motion.RootYawOffsetRad = 0.0f;
    } else if (SafeDeltaSec > 0.0f) {
        const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
        const f32 PreviousTimeSec = std::max(0.0f, Motion.ClipTimeSec - SafeDeltaSec * Playing.Variant.TimeScale);
        const MotionRoot From = SampleMotionRoot(Database, Playing.SourceIndex, PreviousTimeSec);
        const MotionRoot To = SampleMotionRoot(Database, Playing.SourceIndex, Motion.ClipTimeSec);
        const core::Vec2 Step = ClipTravelShown(
            From,
            To,
            Motion.PreviousEntityYawRad + Motion.RootYawOffsetRad,
            Playing.Variant.StrideScale()
        );
        Motion.RootOffsetM += Step - (EntityPositionM - Motion.PreviousEntityPositionM);
        Motion.RootYawOffsetRad = core::WrapSignedRad(
            Motion.RootYawOffsetRad + core::WrapSignedRad(To.YawRad - From.YawRad) -
            core::WrapSignedRad(EntityYawRad - Motion.PreviousEntityYawRad)
        );
        // Pull back toward the capsule, but (when limited) only a share of the clip's own motion this tick: a fast
        // pull would drag a planted foot. A moving capsule also pulls slowly on top; a capsule standing still does not
        // pull the body across the floor (it settles where the clip stopped and catches up once it moves again).
        const core::Vec2 Pull = Motion.RootOffsetM * (1.0f - std::exp2(-SafeDeltaSec / Settings.RootFollowHalfLifeSec));
        f32 YawPull = Motion.RootYawOffsetRad *
            (1.0f - std::exp2(-SafeDeltaSec / std::max(1e-3f, Settings.RootYawFollowHalfLifeSec)));
        core::Vec2 LimitedPull = Pull;
        if (Settings.RootPullRatio > 0.0f) {
            // Capsule travel per tick below which it stands still.
            constexpr f32 StandingTravelM = 1e-5f;
            const bool CapsuleMoves = glm::length(EntityPositionM - Motion.PreviousEntityPositionM) > StandingTravelM;
            const f32 MaxPullM = Settings.RootPullRatio * glm::length(Step) +
                (CapsuleMoves ? Settings.IdlePullSpeedMps * SafeDeltaSec : 0.0f);
            const f32 PullLength = glm::length(Pull);
            if (PullLength > MaxPullM && PullLength > 1e-7f) {
                LimitedPull = Pull * (MaxPullM / PullLength);
            }
            const f32 MaxYawPullRad = Settings.RootPullRatio * std::abs(core::WrapSignedRad(To.YawRad - From.YawRad)) +
                glm::radians(Settings.IdleYawPullDegPerSec) * SafeDeltaSec;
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

// Hybrid blend space after motion matching: the shown root's offset from the capsule fades out with the root follow
// half-lives instead of snapping onto the capsule (the blend space's clips carry no root motion of their own).
void FadeMotionRootOffset(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    // Offset (m, rad) below which the shown root is on the capsule.
    constexpr f32 OnCapsule = 1e-3f;
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    if (!Motion.HasRootFollow || Item.MotionSettings == nullptr) {
        return;
    }
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    Motion.RootOffsetM *= std::exp2(-SafeDeltaSec / std::max(1e-3f, Settings.RootFollowHalfLifeSec));
    Motion.RootYawOffsetRad *= std::exp2(-SafeDeltaSec / std::max(1e-3f, Settings.RootYawFollowHalfLifeSec));
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    Motion.PreviousEntityPositionM =
        core::Vec2{static_cast<f32>(Item.EntityWorldPosition.X), static_cast<f32>(Item.EntityWorldPosition.Z)};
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

// The paths the locomotion debug draw shows (MotionMatchingState::PredictedPathWorldM, PlayingPathWorldM).
void RecordDebugPaths(EvaluationWorkItem& Item) {
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    const core::Vec2 CapsuleM{
        static_cast<f32>(Item.EntityWorldPosition.X),
        static_cast<f32>(Item.EntityWorldPosition.Z)
    };
    const MotionTrajectoryQuery& Predicted = Item.Carried->Trajectory.Path;
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        const core::Vec3 World =
            Item.EntityWorldRotation * core::Vec3{Predicted.PositionsM[Point].x, 0.0f, Predicted.PositionsM[Point].y};
        Motion.PredictedPathWorldM[Point] = CapsuleM + core::Vec2{World.x, World.z};
    }
    const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
    const core::Vec2 ShownM = Motion.HasRootFollow ? CapsuleM + Motion.RootOffsetM : CapsuleM;
    const f32 ShownYawRad = core::YawOf(Item.EntityWorldRotation * core::Axis::Forward) +
        (Motion.HasRootFollow ? Motion.RootYawOffsetRad : 0.0f);
    const MotionRoot From = SampleMotionRoot(Database, Playing.SourceIndex, Motion.ClipTimeSec);
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        const f32 AheadSec = MotionTrajectoryTimesSec[Point] * Playing.Variant.TimeScale;
        const MotionRoot To = SampleMotionRoot(Database, Playing.SourceIndex, Motion.ClipTimeSec + AheadSec);
        Motion.PlayingPathWorldM[Point] =
            ShownM + ClipTravelShown(From, To, ShownYawRad, Playing.Variant.StrideScale());
    }
}

// Records where the character is shown (the capsule plus the root follow offset) for the past trajectory features.
void RecordShownRoot(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    core::Vec2 PositionM{static_cast<f32>(Item.EntityWorldPosition.X), static_cast<f32>(Item.EntityWorldPosition.Z)};
    f32 YawRad = core::YawOf(Forward);
    if (Motion.HasRootFollow) {
        PositionM += Motion.RootOffsetM;
        YawRad += Motion.RootYawOffsetRad;
    }
    RecordMotionRootHistory(Motion.History, PositionM, YawRad, SafeDeltaSec);
}

// With root follow, the pose is matched from where it is shown: the predicted path is moved into the shown root's
// frame. Standing still, the shown root stays where the clip stopped: asking it to walk the leftover offset back to
// the capsule would pick shuffling turn-on-spot frames instead of a calm stance, so the offset fades out as the
// predicted path shortens.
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
    const core::Quat UndoYaw = glm::angleAxis(-Motion.RootYawOffsetRad * Moving, core::Vec3{0.0f, 1.0f, 0.0f});
    for (usize Point = 0; Point < MotionTrajectoryTimesSec.size(); ++Point) {
        const core::Vec3 Position =
            UndoYaw * (core::Vec3{Trajectory.PositionsM[Point].x, 0.0f, Trajectory.PositionsM[Point].y} - Offset);
        const core::Vec3 Direction =
            UndoYaw * core::Vec3{Trajectory.Directions[Point].x, 0.0f, Trajectory.Directions[Point].y};
        Trajectory.PositionsM[Point] = core::Vec2{Position.x, Position.z};
        Trajectory.Directions[Point] = core::Vec2{Direction.x, Direction.z};
    }
}

// The playing clip's own root turn over this tick, for a character whose facing follows the animation.
void ReportMotionTurn(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    const MotionMatchingState& Motion = Item.Carried->MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    if (SafeDeltaSec <= 0.0f || Motion.ClipIndex < 0) {
        return;
    }
    const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
    const f32 PreviousTimeSec = std::max(0.0f, Motion.ClipTimeSec - SafeDeltaSec * Playing.Variant.TimeScale);
    const MotionRoot From = SampleMotionRoot(Database, Playing.SourceIndex, PreviousTimeSec);
    const MotionRoot To = SampleMotionRoot(Database, Playing.SourceIndex, Motion.ClipTimeSec);
    RootMotionDelta& Pending = Item.Carried->PendingRootMotion;
    Pending.TurnActive = true;
    Pending.TurnYawDeltaRad += core::WrapSignedRad(To.YawRad - From.YawRad);
}

}  // namespace

namespace {

// Time between the two clip samples that measure a foot's velocity inside a clip, fixed so a clip reads the same
// whatever the tick rate.
constexpr f32 ClipProbeRateHz = 60.0f;

// An AnimationGraph Animator standing on the ground whose graph's motion matching database is ready (known from the
// state stage on, before the pose is marked animated).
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
        Trajectory.Path = PredictEntityTrajectory(Item, Item.SafeDeltaSec);
    }
}

namespace {

// Model matrices of the joints the pose features read (hips, left foot, right foot) in Pose: the one measure of a pose
// that every match against the pose shown (motion matching's fresh search, state clips, turn-arounds, the blend
// space's phase) starts from.
std::array<core::Mat4, 3> MeasureFeatureJoints(
    const EvaluationWorkItem& Item,
    std::span<const JointLocalTransform> Pose,
    AnimationWorkerScratch& Scratch
) {
    const auto& Joints = Item.State->Joints;
    ComputeModelAndSkinningMatrices(
        *Item.Skeleton,
        Pose,
        Scratch.SourceModelMatrices,
        Item.MeshRun->SkinningMatrices,
        Scratch.VisitState
    );
    return {
        Scratch.SourceModelMatrices[static_cast<usize>(Joints.Hips)],
        Scratch.SourceModelMatrices[static_cast<usize>(Joints.LeftFoot)],
        Scratch.SourceModelMatrices[static_cast<usize>(Joints.RightFoot)],
    };
}

// Feet of Pose (and their velocity since PreviousPose) around the point under the hips.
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

// The feet of the pose shown (the last tick's base pose) and their velocity since the one a tick before.
FootPoseFeature MeasureShownFootPose(const EvaluationWorkItem& Item, f32 DeltaSec, AnimationWorkerScratch& Scratch) {
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    return MeasureFootPose(Item, TransitionSourcePose(Run, *Item.MeshRun), Run.PreviousLocalPoses, DeltaSec, Scratch);
}

// The pose shown (and the one a tick before) measured for a search that has no playing frame to start from;
// nullopt before the character shows two poses.
std::optional<MotionShownPose> MeasureShownMotionPose(const EvaluationWorkItem& Item, f32 DeltaSec) {
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    const std::vector<JointLocalTransform>& Pose = TransitionSourcePose(Run, *Item.MeshRun);
    if (Pose.empty() || Run.PreviousLocalPoses.size() != Pose.size() || DeltaSec <= 0.0f) {
        return std::nullopt;
    }
    AnimationWorkerScratch& Scratch = WorkerScratch();
    const std::array<core::Mat4, 3> Previous = MeasureFeatureJoints(Item, Run.PreviousLocalPoses, Scratch);
    const std::array<core::Mat4, 3> Now = MeasureFeatureJoints(Item, Pose, Scratch);
    // The pose shown travels with the capsule (a jump's clips play in place): the previous pose sits where the capsule
    // was a tick ago, as a database clip's own root motion would have put it.
    const core::Vec2 VelocityMps = Item.Input->LocalMoveVelocityMps;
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

}  // namespace

void SearchMotionMatching(EvaluationWorkItem& Item) {
    if (!UsesMotionMatching(Item) || Item.Carried->MotionMatching.SteadyGaitBlend) {
        return;
    }
    const f32 SafeDeltaSec = Item.SafeDeltaSec;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    MotionMatchingState& Motion = Run.MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    Motion.JumpPending = false;
    if (Motion.TeleportSerial != Item.EntityTeleportSerial) {
        // A teleport (TransformComponent::MarkTeleported) is no travel of the clip's and no path walked: the search
        // starts anew and the shown root starts on the capsule at the new place.
        Motion.TeleportSerial = Item.EntityTeleportSerial;
        Motion.Active = false;
        Motion.History = MotionRootHistory{};
        Motion.HasRootFollow = false;
    }
    MotionTrajectoryQuery Trajectory = Run.Trajectory.Path;
    SeeTrajectoryFromShownRoot(Item, Trajectory);
    if (Settings.Weights.PastTrajectoryWeight > 0.0f) {
        ReadMotionRootHistory(Motion.History, Trajectory);
    }

    const bool ClipValid =
        Motion.Active && Motion.ClipIndex >= 0 && std::cmp_less(Motion.ClipIndex, Database.Clips.size());
    // Clip seconds per second of the variant playing.
    const f32 TimeScale = ClipValid ? Database.Clips[static_cast<usize>(Motion.ClipIndex)].Variant.TimeScale : 1.0f;
    if (ClipValid) {
        Motion.ClipTimeSec += SafeDeltaSec * TimeScale;
        Motion.SinceSearchSec += SafeDeltaSec;
    }
    i64 CurrentFrame =
        ClipValid ? FindMotionFrame(Database, static_cast<u32>(Motion.ClipIndex), Motion.ClipTimeSec) : i64{-1};
    const bool OutOfFrames = CurrentFrame < 0 ||
        Motion.ClipTimeSec >
            Database.Frames[static_cast<usize>(CurrentFrame)].TimeSec + TimeScale / Database.SampleRateHz;
    if (!ClipValid || OutOfFrames || Motion.SinceSearchSec >= Settings.SearchIntervalSec) {
        std::array<f32, MotionFeatureCount> Query{};
        const std::optional<MotionShownPose> Shown =
            CurrentFrame >= 0 ? std::nullopt : MeasureShownMotionPose(Item, SafeDeltaSec);
        BuildMotionQuery(
            Database,
            CurrentFrame >= 0 ? static_cast<usize>(CurrentFrame) : Database.Frames.size(),
            Shown.has_value() ? &*Shown : nullptr,
            Trajectory,
            Query
        );
        // Wanted gait from the speed the capsule is heading for (end of the predicted path).
        MotionGaitQuery Gait{};
        Gait.MinRemainingSec = Settings.MinRemainingSec;
        if (Settings.GaitMismatchCost > 0.0f) {
            const core::Vec2 Last =
                Trajectory.PositionsM.back() - Trajectory.PositionsM[Trajectory.PositionsM.size() - 2];
            const f32 Span =
                MotionTrajectoryTimesSec.back() - MotionTrajectoryTimesSec[MotionTrajectoryTimesSec.size() - 2];
            Gait.Running = glm::length(Last) / Span > Settings.RunSpeedMps ? 1 : 0;
            Gait.MismatchCost = Settings.GaitMismatchCost;
            Gait.RunSpeedMps = Settings.GaitFromSpeed ? Settings.RunSpeedMps : 0.0f;
            Gait.FlightAlsoRuns = Settings.GaitFlightAlsoRuns;
        }
        if (Settings.PhaseMismatchCost > 0.0f) {
            Gait.Phase = WantedMotionPhase(Trajectory, Settings.Phases);
            Gait.PhaseMismatchCost = Settings.PhaseMismatchCost;
        }
        std::vector<u8>& Excluded = WorkerScratch().ExcludedMotionSources;
        Excluded.clear();
        if (!Settings.TurnClips.empty()) {
            const bool Turning = TrajectoryTurns(Trajectory, Settings.TurnClipMinDeg);
            ExcludeTurnClips(Settings.Clips, Turning ? std::span<const std::string>{} : Settings.TurnClips, Excluded);
            Gait.ExcludedSources = Excluded;
        }
        const f32 CurrentCost = (CurrentFrame >= 0 && !OutOfFrames)
            ? MotionFrameCost(Database, Query, static_cast<usize>(CurrentFrame), Gait)
            : std::numeric_limits<f32>::infinity();
        const MotionSearchResult Best =
            SearchMotionDatabase(Database, Query, ClipValid ? Motion.ClipIndex : -1, Motion.ClipTimeSec, 0.2f, Gait);
        Motion.SinceSearchSec = 0.0f;
        Motion.LastQuery = Trajectory;
        Motion.LastCost = std::isfinite(CurrentCost) ? CurrentCost : Best.Cost;
        Motion.CurrentBreakdown = (CurrentFrame >= 0 && !OutOfFrames)
            ? MotionFrameCostBreakdown(Database, Query, static_cast<usize>(CurrentFrame), Gait)
            : MotionFrameCostBreakdown(Database, Query, Database.Frames.size(), Gait);
        Motion.BestBreakdown = Best.FrameIndex >= 0
            ? MotionFrameCostBreakdown(Database, Query, static_cast<usize>(Best.FrameIndex), Gait)
            : MotionFrameCostBreakdown(Database, Query, Database.Frames.size(), Gait);
        if (Best.FrameIndex >= 0 && Best.Cost < CurrentCost - Settings.MinCostImprovement) {
            const MotionDatabaseFrame& Target = Database.Frames[static_cast<usize>(Best.FrameIndex)];
            Motion.JumpPending = true;
            Motion.JumpFromValid = ClipValid;
            Motion.JumpFromClipIndex = Motion.ClipIndex;
            Motion.JumpFromTimeSec = Motion.ClipTimeSec;
            Motion.ClipIndex = static_cast<i32>(Target.ClipIndex);
            Motion.ClipTimeSec = Target.TimeSec;
            Motion.LastCost = Best.Cost;
            Motion.JumpCount += ClipValid ? 1u : 0u;
            Motion.Active = true;
            CurrentFrame = Best.FrameIndex;
        }
    }
    Motion.CurrentFrame = CurrentFrame;
}

namespace {

// Grounded pose by motion matching: plays the frame anim.motion_matching chose; a jump it decided this tick fades
// over from the clip it left (inertialization).
void SampleMotionMatchingPose(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    AnimatorRuntimeComponent& Run = *Item.Carried;
    MotionMatchingState& Motion = Run.MotionMatching;
    const MotionDatabase& Database = *Item.MotionDatabasePtr;
    if (Motion.JumpPending && Motion.JumpFromValid && Motion.ClipIndex >= 0 && !Item.MeshRun->LocalPoses.empty() &&
        SafeDeltaSec > 0.0f) {
        // Clip seconds per second of the clip left, and the frame jumped to.
        const f32 FromTimeScale = Database.Clips[static_cast<usize>(Motion.JumpFromClipIndex)].Variant.TimeScale;
        const MotionDatabaseFrame Target{
            .ClipIndex = static_cast<u32>(Motion.ClipIndex),
            .TimeSec = Motion.ClipTimeSec,
        };
        // Source velocity: the old clip's own motion over this tick, carried onto the pose last shown.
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
            std::max(0.0f, Motion.JumpFromTimeSec - SafeDeltaSec * FromTimeScale),
            Scratch.PoseB,
            Scratch
        );
        Scratch.TransitionSource = TransitionSourcePose(Run, *Item.MeshRun);
        StepPoseBack(Scratch.PoseA, Scratch.PoseB, Scratch.TransitionSource, Scratch.TransitionSourcePrevious);
        // The destination's own motion over the tick before it, so the jump keeps one velocity.
        SampleMotionMatchingClip(Item, Target.ClipIndex, Target.TimeSec, Scratch.TransitionClipNow, Scratch);
        const f32 TargetTimeScale = Database.Clips[Target.ClipIndex].Variant.TimeScale;
        SampleMotionMatchingClip(
            Item,
            Target.ClipIndex,
            std::max(0.0f, Target.TimeSec - SafeDeltaSec * TargetTimeScale),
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
    ReportMotionTurn(Item, SafeDeltaSec);
    EmitMotionMatchingFootsteps(Item, Scratch.SourceModelMatrices, SafeDeltaSec);
    UpdateMotionRootFollow(Item, SafeDeltaSec);
    RecordShownRoot(Item, SafeDeltaSec);
    RecordDebugPaths(Item);
    const MotionDatabaseClip& Playing = Database.Clips[static_cast<usize>(Motion.ClipIndex)];
    Item.State->LastActiveClipPath = Database.ClipPaths[Playing.SourceIndex];
    if (CurrentFrame >= 0) {
        // Planar speed the pose itself shows (for stride warping): the raw hips velocity feature of the frame
        // playing without the variant's stride scale, which stride warping adds back.
        const std::span<const f32> Row = Database.Row(static_cast<usize>(CurrentFrame));
        const usize X = MotionFeatureHipsVelocityOffset;
        const usize Z = MotionFeatureHipsVelocityOffset + 2;
        const f32 FeatureSpeedMps = std::hypot(
            Row[X] * Database.Scale[X] + Database.Offset[X],
            Row[Z] * Database.Scale[Z] + Database.Offset[Z]
        );
        // With root follow the pose keeps its own stride (the shown root travels with it): no stride warping.
        Item.Carried->PoseOutput.ClipSpeedMps =
            Item.HasRootOffset ? 0.0f : FeatureSpeedMps / Playing.Variant.StrideScale();
    }
}

// Eases the 2D blend weights toward their new values through two lags in a row, so a change of speed or direction
// starts and ends softly however close together the blend space's clips are.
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

// Turn-around clip pose at TimeSec with the clip's travel removed and the hips facing FacingYawRad (model space).
// Returns the clip's own yaw.
f32 SampleTurnAroundClip(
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
    ComputeModelAndSkinningMatrices(
        Skeleton,
        OutPose,
        Scratch.SourceModelMatrices,
        Item.MeshRun->SkinningMatrices,
        Scratch.VisitState
    );
    MotionRoot Root =
        ComputeMotionRoot(Scratch.SourceModelMatrices[static_cast<usize>(Hips)], BindModelRotation(Skeleton, Hips));
    const f32 ClipYawRad = Root.YawRad;
    Root.YawRad -= FacingYawRad;
    RemoveMotionRoot(Skeleton, Hips, Root, Scratch.SourceModelMatrices, OutPose);
    return ClipYawRad;
}

// The clip that turns the way the character goes and the entry time whose feet are closest to the pose shown.
void StartTurnAround(EvaluationWorkItem& Item, f32 TurnRad, f32 SafeDeltaSec) {
    constexpr f32 EntryStepSec = 1.0f / 30.0f;
    AnimationWorkerScratch& Scratch = WorkerScratch();
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const f32 Sign = TurnRad >= 0.0f ? 1.0f : -1.0f;
    const FootPoseFeature Shown = MeasureShownFootPose(Item, SafeDeltaSec, Scratch);
    f32 BestDistanceM = std::numeric_limits<f32>::infinity();
    TurnAroundState Best{};
    // Walk clips come first, run clips after them.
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
                    .StartTimeSec = TimeSec,
                };
            }
        }
    }
    if (Best.Active) {
        const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
        Best.StartYawRad = core::YawOf(Forward);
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

// The active state's air pose (AnimationStateClipDescription::AirClipPath) blended over the state clip's pose: the air
// clip is sampled by how fast the character rises or falls, so the rise, apex and fall fit any jump height.
void BlendAirPose(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    const LocomotionAdjustmentState& Motion = Item.Carried->Locomotion;
    // A paused animation (no time step) holds its pose.
    if (!Item.AirStateClip.Clip || !Motion.HasPreviousEntity || SafeDeltaSec <= 0.0f) {
        return;
    }
    const AirPoseSample Air = SampleAirPose(
        Run.StateLocalTimeSec - Item.AirStartSec,
        Item.AirBlendSec,
        static_cast<f32>(Item.EntityWorldPosition.OffsetFrom(Motion.PreviousEntityWorld).y) / SafeDeltaSec,
        Item.AirRiseSpeedMps,
        Item.AirFallSpeedMps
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

void BlendLandPose(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const ResolvedClipRef& Clip =
        Run.LandingMovingClip >= 0 && std::cmp_less(Run.LandingMovingClip, Item.MovingLandClips.size())
        ? Item.MovingLandClips[static_cast<usize>(Run.LandingMovingClip)]
        : Item.LandClip;
    const std::optional<f32> Weight = Clip.Clip && Run.ActiveState == LocomotionAnimationState::Grounded
        ? LandPoseWeight(Run.LandingTimeSec, Clip.Clip->DurationSec, Item.LandBlendOutSec)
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
    Run.LandingTimeSec += SafeDeltaSec;
}

// On the tick a state starts: where its clip starts. A character already on the way down skips the take-off.
f32 StateStartSec(const EvaluationWorkItem& Item) {
    const LocomotionAdjustmentState& Motion = Item.Carried->Locomotion;
    const bool Falling =
        Motion.HasPreviousEntity && Item.EntityWorldPosition.OffsetFrom(Motion.PreviousEntityWorld).y < -1e-3f;
    return Falling ? Item.FallStartSec : 0.0f;
}

// On the tick a state starts: the moving clip whose first pose continues the feet shown, or -1 for the normal clip.
i32 ChooseMovingStateClip(const EvaluationWorkItem& Item, f32 StartSec, f32 SafeDeltaSec) {
    constexpr f32 StepSec = 1.0f / ClipProbeRateHz;
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    const auto& Joints = Item.State->Joints;
    const usize JointCount = Item.Skeleton->Joints.size();
    if (Item.Input->LocomotionSpeedMps < Item.MovingStateSpeedMps || Joints.Hips < 0 || Joints.LeftFoot < 0 ||
        Joints.RightFoot < 0 || TransitionSourcePose(Run, *Item.MeshRun).size() != JointCount ||
        Run.PreviousLocalPoses.size() != JointCount) {
        return -1;
    }
    AnimationWorkerScratch& Scratch = WorkerScratch();
    const FootPoseFeature Shown = MeasureShownFootPose(Item, SafeDeltaSec, Scratch);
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

// Velocity the blend space is asked for. A character with somewhere to go turns to face it, so it takes forward steps;
// stride warping points them along the actual travel until the turn is done.
core::Vec2 BlendSpaceVelocity(const LocomotionInputRuntimeComponent& Input) {
    const core::Vec2& VelocityMps = Input.LocalMoveVelocityMps;
    if (glm::dot(VelocityMps, VelocityMps) <= 1e-4f && Input.LocomotionSpeedMps > 0.02f) {
        return core::YawForwardXz(0.0f) * Input.LocomotionSpeedMps;
    }
    return glm::length(Input.LocalMoveInput) > 0.05f ? core::YawForwardXz(0.0f) * glm::length(VelocityMps)
                                                     : VelocityMps;
}

}  // namespace

// The walk cycle phase whose feet continue the last pose of a finished turn or jump. With Standing, only where the
// feet are counts: the character starts to walk with one foot planted and the other passing it.
void MatchPhaseToShownPose(EvaluationWorkItem& Item, f32 SafeDeltaSec, bool Standing) {
    constexpr i32 PhaseSteps = 24;
    AnimationWorkerScratch& Scratch = WorkerScratch();
    AnimatorRuntimeComponent& Run = *Item.Carried;
    usize Strongest = Item.GraphSamples2D.size();
    for (usize Index = 0; Index < std::min(Run.BlendWeights.size(), Item.GraphSamples2D.size()); ++Index) {
        if (glm::length(Item.GraphSamples2D[Index].VelocityLocal) > 0.1f && Item.GraphSamples2D[Index].Ref.Clip &&
            (Strongest == Item.GraphSamples2D.size() || Run.BlendWeights[Index] > Run.BlendWeights[Strongest])) {
            Strongest = Index;
        }
    }
    if (Run.BlendWeights.empty() || Standing) {
        // Coming from another state or from standing: the cycle closest to the current velocity.
        const core::Vec2 VelocityMps = BlendSpaceVelocity(*Item.Input);
        f32 ClosestMps = std::numeric_limits<f32>::infinity();
        for (usize Index = 0; Index < Item.GraphSamples2D.size(); ++Index) {
            const EvaluateSampleInput& Sample = Item.GraphSamples2D[Index];
            const f32 OffMps = glm::length(Sample.VelocityLocal - VelocityMps);
            if (glm::length(Sample.VelocityLocal) > 0.1f && Sample.Ref.Clip && OffMps < ClosestMps) {
                ClosestMps = OffMps;
                Strongest = Index;
            }
        }
    }
    if (Strongest == Item.GraphSamples2D.size()) {
        return;
    }
    const FootPoseFeature Shown = MeasureShownFootPose(Item, SafeDeltaSec, Scratch);
    const ResolvedClipRef Ref = Item.GraphSamples2D[Strongest].Ref;
    f32 BestDistanceM = std::numeric_limits<f32>::infinity();
    for (i32 Step = 0; Step < PhaseSteps; ++Step) {
        const f32 Phase = static_cast<f32>(Step) / static_cast<f32>(PhaseSteps);
        const f32 TimeSec = Phase * Ref.Clip->DurationSec;
        SampleResolvedClip(*Item.Skeleton, Ref, TimeSec, true, Scratch.PoseA, Scratch, nullptr);
        SampleResolvedClip(
            *Item.Skeleton,
            Ref,
            TimeSec + Ref.Clip->DurationSec - SafeDeltaSec,
            true,
            Scratch.PoseB,
            Scratch,
            nullptr
        );
        FootPoseFeature Candidate = MeasureFootPose(Item, Scratch.PoseA, Scratch.PoseB, SafeDeltaSec, Scratch);
        if (Standing) {
            const core::Vec2& Intent = Item.Input->LocalMoveInput;
            // Foot 0 is the left foot; [x, z] x is the character's right (core::Axis::Right).
            const usize Outer = Intent.x < 0.0f ? 0u : 1u;
            // A start that turns steps out with the foot on that side, so the legs do not cross.
            if (std::abs(RemainingTurnRad(Intent)) > core::ToRadians(Item.Graph->FirstStepTurnDeg).Value &&
                glm::dot(Candidate.VelocitiesMps[Outer], core::Axis::Forward) <=
                    glm::dot(Candidate.VelocitiesMps[1u - Outer], core::Axis::Forward)) {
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

// Walking off from standing starts the walk cycle at the step the standing feet can take.
void MatchFirstStep(EvaluationWorkItem& Item, const core::Vec2& VelocityMps, f32 SafeDeltaSec) {
    constexpr f32 StartSpeedMps = 0.05f;
    constexpr f32 StandingWeight = 0.001f;
    const AnimatorRuntimeComponent& Run = *Item.Carried;
    const auto& Joints = Item.State->Joints;
    const usize JointCount = Item.Skeleton->Joints.size();
    if (SafeDeltaSec <= 0.0f || glm::length(VelocityMps) < StartSpeedMps ||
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
        MatchPhaseToShownPose(Item, SafeDeltaSec, true);
    }
}

}  // namespace

// Hybrid source choice (MotionMatchingDescription::SteadyGaitBlend); see AnimationEvaluation.h.
void UpdateGroundedSource(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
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
    if (SafeDeltaSec <= 0.0f || !Run.Trajectory.Predicted || Run.PendingInertialization) {
        return;
    }
    const MotionMatchingDescription& Settings = *Item.MotionSettings;
    const bool RootOnCapsule = !Motion.HasRootFollow ||
        (glm::length(Motion.RootOffsetM) <= Settings.SteadyGaitRootOffsetM &&
         std::abs(Motion.RootYawOffsetRad) <= glm::radians(Settings.SteadyGaitTurnDeg) * 0.5f);
    const bool Steady =
        IsSteadyGait(Run.Trajectory.Path, glm::radians(Settings.SteadyGaitTurnDeg), Settings.Phases) && RootOnCapsule;
    Motion.SteadyGaitSec = Steady ? Motion.SteadyGaitSec + SafeDeltaSec : 0.0f;
    const bool WantBlend = Motion.SteadyGaitBlend ? Steady : Motion.SteadyGaitSec >= Settings.SteadyGaitHoldSec;
    if (WantBlend == Motion.SteadyGaitBlend) {
        return;
    }
    // Fade over from the pose last shown.
    Run.FrozenTransitionPose = TransitionSourcePose(Run, *Item.MeshRun);
    Run.PendingInertialization = true;
    ++Motion.SourceSwitchCount;
    Motion.SteadyGaitBlend = WantBlend;
    Motion.SteadyGaitSec = 0.0f;
    // Either way the source starts fresh: motion matching searches anew, the blend space picks the cycle phase whose
    // feet continue the pose shown. The shown root keeps its offset from the capsule: the blend space fades it out,
    // motion matching carries it on.
    Motion.Active = false;
    Motion.History = MotionRootHistory{};
    if (WantBlend) {
        Run.BlendWeights.clear();
        MatchPhaseToShownPose(Item, SafeDeltaSec);
    }
}

// Starts, advances and ends the turn-around clip; runs before the pose is sampled, so a change can snapshot the
// pose last shown for the inertialized transition.
void UpdateTurnAround(EvaluationWorkItem& Item, f32 SafeDeltaSec) {
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const auto& Joints = Item.State->Joints;
    const bool Usable = !Item.TurnAroundClips.empty() && Run.ActiveState == LocomotionAnimationState::Grounded &&
        Item.GraphPlayer != nullptr && !Run.PendingInertialization && Joints.Hips >= 0 && Joints.LeftFoot >= 0 &&
        Joints.RightFoot >= 0 && Item.MeshRun->LocalPoses.size() == Item.Skeleton->Joints.size() &&
        Run.PreviousLocalPoses.size() == Item.MeshRun->LocalPoses.size() && Item.MotionDatabasePtr == nullptr &&
        // A hot reload may have taken clips away.
        std::cmp_less(Run.TurnAround.ClipIndex, Item.TurnAroundClips.size());
    if (!Usable) {
        Run.TurnAround = TurnAroundState{};
        return;
    }
    if (SafeDeltaSec <= 0.0f) {
        return;
    }
    const TurnAroundDescription& Settings = Item.Graph->TurnAround;
    const core::Vec2 Intent = Item.Input->LocalMoveInput;
    const bool HasIntent = glm::length(Intent) > 0.05f;
    const f32 IntentTurnRad = RemainingTurnRad(Intent);
    const bool WasActive = Run.TurnAround.Active;
    Run.TurnAround.ElapsedSec += SafeDeltaSec;
    if (WasActive) {
        const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
        const f32 GoalErrorRad = core::WrapSignedRad(
            core::YawOf(Forward) + IntentTurnRad - Run.TurnAround.StartYawRad - Run.TurnAround.TurnYawRad
        );
        const bool Changed = !HasIntent || std::abs(GoalErrorRad) > core::ToRadians(Settings.CancelAngleDeg).Value;
        if (Changed || Run.TurnAround.ElapsedSec >= Settings.DurationSec) {
            Run.TurnAround = TurnAroundState{};
            MatchPhaseToShownPose(Item, SafeDeltaSec);
        }
    }
    // Moving one way and asked to go the other: a start from rest that has to turn first is not a turn-around.
    const bool Opposed = glm::dot(Item.Input->LocalMoveVelocityMps, Intent) < 0.0f;
    // The clips turn upright: over crouched legs they would leave a planted foot out of reach.
    const bool Crouching = Item.Crouch != nullptr && Item.Crouch->Enabled && Item.Input->Crouching;
    if (!Run.TurnAround.Active && !Crouching && HasIntent && Opposed &&
        Item.Input->LocomotionSpeedMps >= Settings.MinSpeedMps &&
        std::abs(IntentTurnRad) >= glm::radians(Settings.MinAngleDeg.Value)) {
        StartTurnAround(Item, IntentTurnRad, SafeDeltaSec);
    }
    if (WasActive != Run.TurnAround.Active) {
        Run.FrozenTransitionPose = TransitionSourcePose(Run, *Item.MeshRun);
        Run.PendingInertialization = true;
        Run.TurnAround.OwnsTransition = true;
        Run.MotionMatching.OwnsTransition = false;
    }
}

namespace {

// Feet [left, right] that stand still on the clip's own ground at TimeSec.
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
        ComputeModelAndSkinningMatrices(
            *Item.Skeleton,
            Scratch.PoseA,
            Scratch.SourceModelMatrices,
            Item.MeshRun->SkinningMatrices,
            Scratch.VisitState
        );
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

// Replaces the blend space pose while a turn-around plays.
void ApplyTurnAroundPose(EvaluationWorkItem& Item) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    const TurnAroundState& Turn = Item.Carried->TurnAround;
    if (!Turn.Active) {
        if (Turn.OwnsTransition) {
            // Stride warping was off during the turn: bring it back over the blend instead of in one tick.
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
    const f32 Fraction = std::clamp(Turn.ElapsedSec / Item.Graph->TurnAround.DurationSec, 0.0f, 1.0f);
    const f32 TimeSec = Turn.StartTimeSec + (EndSec - Turn.StartTimeSec) * Fraction;
    const f32 Sign = Turn.TurnYawRad >= 0.0f ? 1.0f : -1.0f;
    const f32 StartYaw = SampleTurnAroundClip(Item, ClipIndex, Turn.StartTimeSec, 0.0f, Scratch.PoseA, Scratch);
    const f32 EndYaw = SampleTurnAroundClip(Item, ClipIndex, EndSec, 0.0f, Scratch.PoseA, Scratch);
    const f32 NowYaw = SampleTurnAroundClip(Item, ClipIndex, TimeSec, 0.0f, Scratch.PoseA, Scratch);
    const f32 ClipTurnRad = ContinuousTurnRad(EndYaw, StartYaw, Sign);
    const f32 Progress = ContinuousTurnRad(NowYaw, StartYaw, Sign) / (Sign * std::max(0.5f, Sign * ClipTurnRad));
    const core::Vec3 Forward = Item.EntityWorldRotation * core::Axis::Forward;
    const f32 FacingYaw = Turn.StartYawRad + Turn.TurnYawRad * Progress - core::YawOf(Forward);
    SampleTurnAroundClip(Item, ClipIndex, TimeSec, FacingYaw, Item.MeshRun->LocalPoses, Scratch);
    Item.Carried->PoseOutput.ClipContacts = FindClipContacts(Item, Item.TurnAroundClips[ClipIndex], TimeSec, Scratch);
    Item.Carried->PoseOutput.ClipSpeedMps = 0.0f;  // the clip's own steps: no stride warping
}

}  // namespace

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
    bool& CheckActionFinish
) {
    AnimationWorkerScratch& Scratch = WorkerScratch();
    EntityAnimationCache& State = *Item.State;
    AnimatorRuntimeComponent& Run = *Item.Carried;
    const asset::SkeletonAssetData& Skeleton = *Item.Skeleton;

    if (Run.ActiveState != LocomotionAnimationState::Grounded) {
        // Leaving Grounded ends the motion matching playback: coming back starts with a fresh search. The shown
        // root's offset from the capsule fades out meanwhile, so landing does not snap it by the distance flown.
        FadeMotionRootOffset(Item, SafeDeltaSec);
        Run.MotionMatching.Active = false;
        Run.MotionMatching.History = MotionRootHistory{};
        Run.BlendWeights.clear();
    } else if (
        Item.MotionDatabasePtr && !Item.MotionDatabasePtr->IsEmpty() && Item.MotionSettings != nullptr &&
        !Run.MotionMatching.SteadyGaitBlend
    ) {
        SampleMotionMatchingPose(Item, SafeDeltaSec);
        return;
    }
    if (Run.ActiveState == LocomotionAnimationState::Grounded && !Item.GraphSamples2D.empty()) {
        if (Run.MotionMatching.SteadyGaitBlend) {
            FadeMotionRootOffset(Item, SafeDeltaSec);
        }
        const core::Vec2 QueryVelocity = BlendSpaceVelocity(*Item.Input);
        MatchFirstStep(Item, QueryVelocity, SafeDeltaSec);
        EvaluateBlendSpace2DWeights(Item.Graph->LocomotionSamples2D, QueryVelocity, Scratch.BlendWeights);
        SmoothBlendWeights(Item.Graph->BlendWeightHalfLifeSec, SafeDeltaSec, Run, Scratch.BlendWeights);
        State.LastBlendWeights2D = Scratch.BlendWeights;
        State.LastBlendClips2D.reserve(Item.Graph->LocomotionSamples2D.size());
        for (const BlendSpaceSample2D& SampleDescription : Item.Graph->LocomotionSamples2D) {
            State.LastBlendClips2D.push_back(SampleDescription.ClipPath);
        }

        core::Vec2 BlendedClipVelocity{0.0f, 0.0f};
        for (usize SIndex = 0; SIndex < std::min(Scratch.BlendWeights.size(), Item.GraphSamples2D.size()); ++SIndex) {
            BlendedClipVelocity += Scratch.BlendWeights[SIndex] * Item.GraphSamples2D[SIndex].VelocityLocal;
        }
        Item.Carried->PoseOutput.ClipSpeedMps = glm::length(BlendedClipVelocity);
        if (Item.Carried->PoseOutput.ClipSpeedMps > 0.1f) {
            Item.Carried->PoseOutput.ClipDirection = BlendedClipVelocity / Item.Carried->PoseOutput.ClipSpeedMps;
        }

        // Phase-synchronized cycle duration across active 2D blend space clips.
        f32 WeightedDuration = 0.0f;
        f32 MovingWeightSum = 0.0f;
        for (usize SIndex = 0; SIndex < std::min(Scratch.BlendWeights.size(), Item.GraphSamples2D.size()); ++SIndex) {
            const f32 W = Scratch.BlendWeights[SIndex];
            const EvaluateSampleInput& SIn = Item.GraphSamples2D[SIndex];
            if (W > 1e-4f && SIn.Ref.Clip && glm::length(SIn.VelocityLocal) > 0.1f &&
                SIn.Ref.Clip->DurationSec > 0.05f) {
                WeightedDuration += W * (SIn.Ref.Clip->DurationSec / std::max(0.1f, SIn.PlaybackScale));
                MovingWeightSum += W;
            }
        }
        const f32 EffectiveDuration = (MovingWeightSum > 1e-3f) ? (WeightedDuration / MovingWeightSum) : 1.0f;
        if (EffectiveDuration > 1e-4f && std::abs(SafeDeltaSec) > 0.0f) {
            Run.NormalizedPhase = std::fmod(Run.NormalizedPhase + (SafeDeltaSec / EffectiveDuration), 1.0f);
            if (Run.NormalizedPhase < 0.0f) {
                Run.NormalizedPhase += 1.0f;
            }
        }

        // Emit deterministic footstep/locomotion notifies when phase crosses threshold.
        const f32 PlanarSpeed = std::max(Item.Input->LocomotionSpeedMps, glm::length(QueryVelocity));
        if (SafeDeltaSec > 0.0f) {
            for (const AnimationNotifyTriggerDescription& Notify : Item.Graph->LocomotionNotifies) {
                if (PlanarSpeed >= Notify.MinSpeedMps &&
                    DidPhaseCrossThreshold(PreviousNormalizedPhase, Run.NormalizedPhase, Notify.NormalizedPhase)) {
                    State.LocalNotifies.push_back(
                        AnimationNotifyMessage{
                            .Source = {},
                            .EventName = Notify.EventName,
                            .NormalizedPhase = Run.NormalizedPhase,
                            .LocomotionSpeedMps = PlanarSpeed,
                        }
                    );
                }
            }
        }

        // Multi-clip pose accumulation across non-zero 2D blend weights.
        bool InitializedAccumulated = false;
        f32 AccumulatedWeight = 0.0f;
        for (usize SIndex = 0; SIndex < std::min(Scratch.BlendWeights.size(), Item.GraphSamples2D.size()); ++SIndex) {
            const f32 W = Scratch.BlendWeights[SIndex];
            if (W <= 1e-4f) {
                continue;
            }
            const EvaluateSampleInput& SIn = Item.GraphSamples2D[SIndex];
            const bool IsStationary = glm::length(SIn.VelocityLocal) <= 0.1f;
            const f32 SampleTime = (IsStationary || !SIn.Ref.Clip) ? Run.CurrentTimeSec
                                                                   : (Run.NormalizedPhase * SIn.Ref.Clip->DurationSec);

            if (!InitializedAccumulated) {
                SampleResolvedClip(
                    Skeleton,
                    SIn.Ref,
                    SampleTime,
                    true,
                    Item.MeshRun->LocalPoses,
                    Scratch,
                    &Item.State->ClipMorphs
                );
                AccumulatedWeight = W;
                InitializedAccumulated = true;
            } else {
                SampleResolvedClip(Skeleton, SIn.Ref, SampleTime, true, Scratch.PoseA, Scratch, nullptr);
                const f32 NewAccumulated = AccumulatedWeight + W;
                const f32 Alpha = W / std::max(1e-6f, NewAccumulated);
                BlendLocalPoses(Item.MeshRun->LocalPoses, Scratch.PoseA, Alpha, Scratch.PoseB);
                Item.MeshRun->LocalPoses.swap(Scratch.PoseB);
                AccumulatedWeight = NewAccumulated;
            }
        }
        if (!InitializedAccumulated) {
            InitializeBindPose(Skeleton, Item.MeshRun->LocalPoses);
        }
        ApplyTurnAroundPose(Item);
    } else {
        const f32 PreviousStateTime = std::max(0.0f, Run.StateLocalTimeSec - SafeDeltaSec);
        SampleResolvedClip(
            Skeleton,
            Item.ActiveStateClip,
            Run.StateLocalTimeSec,
            Item.ActiveStateLooping,
            Item.MeshRun->LocalPoses,
            Scratch,
            &Item.State->ClipMorphs
        );
        if (Item.ActiveStateExtractsRootMotion) {
            ExtractRootThisTick = true;
        }
        BlendAirPose(Item, SafeDeltaSec);
        RootMotionClipRef = Item.ActiveStateClip;
        RootPreviousEvaluationTime = PreviousStateTime;
        RootCurrentEvaluationTime = Run.StateLocalTimeSec;
        RootLooping = Item.ActiveStateLooping;
        CheckActionFinish = !Item.ActiveStateLooping && !Run.ActionStateName.empty() &&
            Run.ActiveState == LocomotionAnimationState::CustomState &&
            Run.ActiveCustomStateName == Run.ActionStateName;
        if (Item.ActiveStateClip.Clip) {
            State.LastActiveClipPath = Item.ActiveStateClip.Clip->LogicalPath;
        }
    }
}

}  // namespace plana::anim
