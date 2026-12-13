#include "plana/anim/LocomotionAdjustment.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/Inertialization.h"
#include "plana/anim/TwoBoneIk.h"

namespace plana::anim {

namespace {

// A position jump faster than this between two ticks is a teleport, not motion.
constexpr f32 TeleportSpeedMps = 60.0f;

// 0 to 1 over 0 <= X <= 1, starting and ending at rest with no jolt, and its rate.
f32 SmoothRamp(f32 X) noexcept {
    const f32 P = std::clamp(X, 0.0f, 1.0f);
    return P * P * P * ((P * ((P * 6.0f) - 15.0f)) + 10.0f);
}
f32 SmoothRampRate(f32 X) noexcept {
    const f32 P = std::clamp(X, 0.0f, 1.0f);
    return 30.0f * P * P * (P - 1.0f) * (P - 1.0f);
}

// Share of a settling step's travel done at progress P (0 to 1).
f32 SettleTravel(f32 P, const FootLockComponent& Settings) noexcept {
    return SmoothRamp((P - Settings.SettleTravelStartFraction) / (1.0f - Settings.SettleTravelStartFraction));
}
// Height of a settling step at progress P as a share of its peak, and its rate per unit of progress.
f32 SettleHeight(f32 P, f32 LiftFraction) noexcept {
    return std::min(SmoothRamp(P / LiftFraction), SmoothRamp((1.0f - P) / LiftFraction));
}
f32 SettleHeightRate(f32 P, f32 LiftFraction) noexcept {
    return P < 0.5f ? SmoothRampRate(P / LiftFraction) / LiftFraction
                    : -SmoothRampRate((1.0f - P) / LiftFraction) / LiftFraction;
}

core::Quat ParentModelRotation(
    const asset::SkeletonAssetData& Skeleton,
    i32 JointIndex,
    const std::vector<JointLocalTransform>& Pose
) noexcept {
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    const usize Count = std::min(Skeleton.Joints.size(), Pose.size());
    i32 Parent = Skeleton.Joints[static_cast<usize>(JointIndex)].ParentIndex;
    usize Hops = 0;
    while (IsValidJointIndex(Parent, Count) && Hops < Count) {
        Rotation = Pose[static_cast<usize>(Parent)].Rotation * Rotation;
        Parent = Skeleton.Joints[static_cast<usize>(Parent)].ParentIndex;
        ++Hops;
    }
    return core::SafeNormalizeQuat(Rotation);
}

// Applies a model-space rotation about the joint's own pivot to its local rotation.
void RotateJointInModelSpace(
    const asset::SkeletonAssetData& Skeleton,
    i32 JointIndex,
    const core::Quat& ModelDelta,
    std::vector<JointLocalTransform>& Pose
) noexcept {
    if (!IsValidJointIndex(JointIndex, std::min(Skeleton.Joints.size(), Pose.size()))) {
        return;
    }
    const core::Quat Parent = ParentModelRotation(Skeleton, JointIndex, Pose);
    JointLocalTransform& Local = Pose[static_cast<usize>(JointIndex)];
    Local.Rotation = core::SafeNormalizeQuat(glm::inverse(Parent) * ModelDelta * Parent * Local.Rotation);
}

// The character's left (model space): a positive turn about it tips up toward forward.
constexpr core::Vec3 LeftAxis{-core::Axis::Right.x, -core::Axis::Right.y, -core::Axis::Right.z};

core::Vec3 JointModelPosition(const std::vector<core::Mat4>& ModelMatrices, i32 JointIndex) noexcept {
    const core::Mat4& Matrix = ModelMatrices[static_cast<usize>(JointIndex)];
    return core::Vec3{Matrix[3].x, Matrix[3].y, Matrix[3].z};
}

core::Vec3 SafeInverseScale(const core::Vec3& Scale) noexcept {
    return core::Vec3{
        (std::abs(Scale.x) > 1e-5f) ? (1.0f / Scale.x) : 1.0f,
        (std::abs(Scale.y) > 1e-5f) ? (1.0f / Scale.y) : 1.0f,
        (std::abs(Scale.z) > 1e-5f) ? (1.0f / Scale.z) : 1.0f,
    };
}

core::WorldPosition64 ModelToWorld(const LocomotionFrameInfo& Frame, const core::Vec3& ModelPosition) noexcept {
    return Frame.EntityWorldPosition.Translated(Frame.EntityWorldRotation * (ModelPosition * Frame.EntityWorldScale));
}

core::Vec3 WorldToModel(const LocomotionFrameInfo& Frame, const core::WorldPosition64& WorldPosition) noexcept {
    const core::DVec3 Offset = WorldPosition.OffsetFrom(Frame.EntityWorldPosition);
    const core::Vec3 Local = glm::inverse(Frame.EntityWorldRotation) * core::Vec3{Offset};
    return Local * SafeInverseScale(Frame.EntityWorldScale);
}

// World offset from From to To on the ground plane.
core::Vec3 PlanarOffset(const core::WorldPosition64& To, const core::WorldPosition64& From) noexcept {
    const core::DVec3 Offset = To.OffsetFrom(From);
    return core::Vec3{static_cast<f32>(Offset.x), 0.0f, static_cast<f32>(Offset.z)};
}

struct LegJoints {
    i32 Thigh = -1;
    i32 Calf = -1;
    i32 Foot = -1;
    i32 Toes = -1;
};

// Moves the foot to TargetModel with the model-space orientation FootModelRotation; the knee points forward.
void SolveLegTo(
    const asset::SkeletonAssetData& Skeleton,
    const LegJoints& Leg,
    const core::Vec3& TargetModel,
    const core::Quat& FootModelRotation,
    std::vector<JointLocalTransform>& Pose,
    std::vector<core::Mat4>& ModelMatrices,
    std::vector<core::Mat4>& SkinningMatrices,
    std::vector<u8>& VisitState
) {
    // A false return only means a limb joint is missing; the pose is then kept as is.
    (void)SolveTwoBoneIk(
        Skeleton,
        Pose,
        ModelMatrices,
        SkinningMatrices,
        TwoBoneIkTarget{
            .Enabled = true,
            .RootJointIndex = Leg.Thigh,
            .MidJointIndex = Leg.Calf,
            .EndJointIndex = Leg.Foot,
            .TargetModelPosition = TargetModel,
            .PoleVectorModelDirection = core::Axis::Forward,
            .Weight = 1.0f,
            .OverrideEndModelRotation = true,
            .TargetEndModelRotation = FootModelRotation,
            .EndRotationWeight = 1.0f,
        },
        &VisitState
    );
}

// Moves the foot to TargetModel, keeping its model-space orientation.
void SolveLegTo(
    const asset::SkeletonAssetData& Skeleton,
    const LegJoints& Leg,
    const core::Vec3& TargetModel,
    std::vector<JointLocalTransform>& Pose,
    std::vector<core::Mat4>& ModelMatrices,
    std::vector<core::Mat4>& SkinningMatrices,
    std::vector<u8>& VisitState
) {
    const core::Quat FootModelRotation = core::ExtractRotation(ModelMatrices[static_cast<usize>(Leg.Foot)]);
    SolveLegTo(Skeleton, Leg, TargetModel, FootModelRotation, Pose, ModelMatrices, SkinningMatrices, VisitState);
}

// Model-space rotation of a joint in the bind pose, where the feet stand flat.
core::Quat BindModelRotation(const asset::SkeletonAssetData& Skeleton, i32 JointIndex) noexcept {
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    i32 Joint = JointIndex;
    usize Hops = 0;
    while (IsValidJointIndex(Joint, Skeleton.Joints.size()) && Hops < Skeleton.Joints.size()) {
        Rotation = Skeleton.Joints[static_cast<usize>(Joint)].BindRotation * Rotation;
        Joint = Skeleton.Joints[static_cast<usize>(Joint)].ParentIndex;
        ++Hops;
    }
    return Rotation;
}

// Rotation about the ball that gives the foot (ankle to ball, AnkleToBall) the pitch it has in the bind pose, keeping
// its heading.
core::Quat FlatFootRotation(
    const asset::SkeletonAssetData& Skeleton,
    const LegJoints& Leg,
    const core::Vec3& AnkleToBall
) noexcept {
    const core::Quat Identity{1.0f, 0.0f, 0.0f, 0.0f};
    if (!IsValidJointIndex(Leg.Toes, Skeleton.Joints.size())) {
        return Identity;
    }
    const asset::SkeletonJointDescription& Toes = Skeleton.Joints[static_cast<usize>(Leg.Toes)];
    if (Toes.ParentIndex != Leg.Foot) {
        return Identity;
    }
    const core::Vec3 BindAnkleToBall = BindModelRotation(Skeleton, Leg.Foot) * Toes.BindTranslation;
    const core::Vec3 Heading{AnkleToBall.x, 0.0f, AnkleToBall.z};
    const f32 HeadingM = glm::length(Heading);
    const f32 BindHeadingM = std::hypot(BindAnkleToBall.x, BindAnkleToBall.z);
    if (!(HeadingM > 1e-4f) || !(BindHeadingM > 1e-4f)) {
        return Identity;
    }
    const f32 PitchRad = std::atan2(AnkleToBall.y, HeadingM);
    const f32 BindPitchRad = std::atan2(BindAnkleToBall.y, BindHeadingM);
    // A positive angle about this axis raises the toes.
    const core::Vec3 Axis = glm::cross(Heading / HeadingM, core::Vec3{0.0f, 1.0f, 0.0f});
    return glm::angleAxis(BindPitchRad - PitchRad, Axis);
}

bool HasLeg(const LegJoints& Leg, usize Count) noexcept {
    return IsValidJointIndex(Leg.Thigh, Count) && IsValidJointIndex(Leg.Calf, Count) &&
        IsValidJointIndex(Leg.Foot, Count);
}

void UpdateFootLock(
    const asset::SkeletonAssetData& Skeleton,
    const LegJoints& Leg,
    const FootLockComponent& Settings,
    const LocomotionFrameInfo& Frame,
    usize Side,
    bool BodyStanding,
    bool OtherFootPlanted,
    FootLockFootState& Foot,
    std::vector<JointLocalTransform>& Pose,
    std::vector<core::Mat4>& ModelMatrices,
    std::vector<core::Mat4>& SkinningMatrices,
    std::vector<u8>& VisitState,
    f32& OutHipsDropM
) {
    const bool HasBall = IsValidJointIndex(Leg.Toes, ModelMatrices.size());
    const core::Vec3 AnkleModel = JointModelPosition(ModelMatrices, Leg.Foot);
    const core::Vec3 SupportModel = HasBall ? JointModelPosition(ModelMatrices, Leg.Toes) : AnkleModel;
    const f32 ContactHeightM = HasBall ? Settings.BallContactHeightM : Settings.ContactHeightM;
    const core::WorldPosition64 AnimatedWorld = ModelToWorld(Frame, SupportModel);
    // Heights are measured from the ground under this foot, which on stairs is not the character's own floor.
    const f32 SupportHeightM = SupportModel.y - Frame.FootFloorM[Side];
    const f64 FloorWorldY =
        Frame.EntityWorldPosition.Y + static_cast<f64>(Frame.FootFloorM[Side] * Frame.EntityWorldScale.y);

    if (Frame.DeltaSec > 0.0f) {
        // A foot held only by its minimum stance stays put but already lifts as the clip swings it.
        bool HeldOff = false;
        f32 SpeedMps = std::numeric_limits<f32>::max();
        if (Foot.HasPrevious) {
            SpeedMps = glm::length(PlanarOffset(AnimatedWorld, Foot.PreviousAnimatedWorld)) / Frame.DeltaSec;
        }
        // With the body standing, a foot on the floor stays where it touched down however the clip still sweeps it
        // (a stop blended in late); the settling step closes the stance.
        const f32 MaxSpeedMps = BodyStanding
            ? std::numeric_limits<f32>::max()
            : Settings.ContactSpeedMps * (Foot.Locked ? Settings.LockedSpeedRatio : 1.0f);
        const bool Contact = Frame.Grounded &&
            (Frame.UsesClipContacts ? Frame.ClipContacts[Side]
                                    : SupportHeightM <= ContactHeightM && SpeedMps <= MaxSpeedMps);
        const f32 UnlockDistanceM = BodyStanding
            ? std::numeric_limits<f32>::max()
            : Settings.UnlockDistanceM * (Frame.UsesClipContacts ? Settings.ClipContactReachRatio : 1.0f);

        if (Foot.Locked) {
            const core::Vec3 Offset = PlanarOffset(Foot.LockWorld, AnimatedWorld);
            // A motion matching jump to a frame whose foot already swings would lift the pinned foot at once and drag
            // it along the floor to the new frame's foot: it stays for a short stance first.
            if (Frame.PoseJumpCount != Foot.LockPoseJumpCount) {
                Foot.LockPoseJumpCount = Frame.PoseJumpCount;
                const bool JustLanded = Foot.LockedSec < Settings.MinStanceSec;
                Foot.JumpHoldSec = JustLanded ? Settings.MinStanceSec - Foot.LockedSec
                                              : (OtherFootPlanted ? Settings.JumpHoldSec : 0.0f);
                Foot.JumpHoldReachM = JustLanded ? std::numeric_limits<f32>::max() : Settings.JumpHoldReachM;
            }
            const bool HeldAfterJump = Foot.JumpHoldSec > 1e-4f && glm::length(Offset) < Foot.JumpHoldReachM;
            Foot.JumpHoldSec = std::max(0.0f, Foot.JumpHoldSec - Frame.DeltaSec);
            Foot.LockedSec += Frame.DeltaSec;
            HeldOff = !Contact && HeldAfterJump;
            if ((!Contact && !HeldAfterJump) || glm::length(Offset) > UnlockDistanceM) {
                Foot.Locked = false;
                // The pinned foot leaves at rest and speeds up into the swing instead of jumping to its speed: the
                // spring below advances the offset of the previous tick by one tick.
                Foot.ReleaseOffsetM =
                    Foot.HasPrevious ? PlanarOffset(Foot.LockWorld, Foot.PreviousAnimatedWorld) : Offset;
                Foot.ReleaseVelocityMps = (Offset - Foot.ReleaseOffsetM) / Frame.DeltaSec;
                Foot.ReleaseOffsetM.y = static_cast<f32>(Foot.LockFloorWorldY - FloorWorldY);
                Foot.ReleaseVelocityMps.y = 0.0f;
            }
        } else if (Contact && !Foot.Settling) {
            Foot.Locked = true;
            Foot.LockedSec = 0.0f;
            Foot.LockPoseJumpCount = Frame.PoseJumpCount;
            Foot.JumpHoldSec = 0.0f;
            Foot.LockWorld = AnimatedWorld.Translated(Foot.ReleaseOffsetM);
            Foot.PinVelocityMps = core::Vec3{0.0f};
            if (BodyStanding && Foot.HasPrevious) {
                // The clip's foot can jump when the stop blends in: the pin starts where the shown foot was and drifts
                // on at its speed (below).
                Foot.LockWorld = Foot.PreviousShownWorld;
                Foot.PinVelocityMps = Foot.ShownVelocityMps;
            }
            Foot.LockFloorWorldY = FloorWorldY + static_cast<f64>(Foot.ReleaseOffsetM.y);
            Foot.LockHeightM = SupportHeightM;
            Foot.ReleaseOffsetM = core::Vec3{0.0f};
            Foot.ReleaseVelocityMps = core::Vec3{0.0f};
        }
        if (Foot.Locked) {
            Foot.PinVelocityMps *= std::exp2(-Frame.DeltaSec / Settings.PinStopHalfLifeSec);
            Foot.LockWorld = Foot.LockWorld.Translated(Foot.PinVelocityMps * Frame.DeltaSec);
        }
        const bool SettleStep = !Foot.Locked && Foot.Settling;
        if (SettleStep) {
            if (Foot.SettleProgress <= 0.0f) {
                const f32 DistanceM = glm::length(PlanarOffset(Foot.LockWorld, AnimatedWorld));
                Foot.SettleDurationSec = Settings.SettleBaseSec + (Settings.SettleSecPerM * DistanceM);
                Foot.SettleHeightM = Settings.SwingClearanceM;
            }
            Foot.SettleProgress = std::min(1.0f, Foot.SettleProgress + (Frame.DeltaSec / Foot.SettleDurationSec));
            const f32 Progress = Foot.SettleProgress;
            // The foot leaves its pin (still held in LockWorld) for the clip's foot, wherever the clip moves it.
            const core::Vec3 PreviousOffsetM = Foot.ReleaseOffsetM;
            Foot.ReleaseOffsetM =
                PlanarOffset(Foot.LockWorld, AnimatedWorld) * (1.0f - SettleTravel(Progress, Settings));
            // Spring velocity that keeps the shown foot's speed if the step is cut short.
            Foot.ReleaseVelocityMps = (Foot.ReleaseOffsetM - PreviousOffsetM) / Frame.DeltaSec;
            Foot.Settling = Progress < 1.0f;
            if (!Foot.Settling) {
                // Landed on the clip's foot: pinned there at once, so it does not follow the clip's last drift.
                Foot.Locked = true;
                Foot.LockWorld = AnimatedWorld;
                Foot.LockFloorWorldY = FloorWorldY;
                Foot.LockHeightM = SupportHeightM;
                Foot.PinVelocityMps = core::Vec3{0.0f};
                Foot.ReleaseOffsetM = core::Vec3{0.0f};
                Foot.ReleaseVelocityMps = core::Vec3{0.0f};
            }
        } else if (!Foot.Locked) {
            DecaySpring(Foot.ReleaseOffsetM, Foot.ReleaseVelocityMps, Settings.ReleaseHalfLifeSec, Frame.DeltaSec);
        }
        f32 LiftGoalM = 0.0f;
        if (Frame.Grounded && (!Foot.Locked || HeldOff) && Foot.HasPrevious) {
            // A released foot catching up with the clip moves faster than the clip's own foot: it swings as fast as
            // it is shown moving, so it does not drag along the floor.
            const core::Vec3 ReleasePlanarMps{Foot.ReleaseVelocityMps.x, 0.0f, Foot.ReleaseVelocityMps.z};
            const core::Vec3 AnimatedPlanarMps =
                PlanarOffset(AnimatedWorld, Foot.PreviousAnimatedWorld) / Frame.DeltaSec;
            const f32 ShownSpeedMps = std::max(SpeedMps, glm::length(AnimatedPlanarMps + ReleasePlanarMps));
            const f32 Swing = glm::smoothstep(
                Settings.ContactSpeedMps,
                Settings.ContactSpeedMps * Settings.FullSwingSpeedRatio,
                ShownSpeedMps
            );
            const f32 SinkMps = std::min(0.0f, SupportHeightM - Foot.PreviousHeightM) / Frame.DeltaSec;
            const f32 HeightAheadM = std::max(0.0f, SupportHeightM + (SinkMps * Settings.LiftLookaheadSec));
            LiftGoalM = std::max(0.0f, (Settings.SwingClearanceM * Swing) - std::min(SupportHeightM, HeightAheadM));
        }
        if (Frame.Grounded) {
            // A blend between a crouched and an upright pose can push the foot through the floor.
            LiftGoalM = std::max(LiftGoalM, -SupportHeightM);
        }
        if (SettleStep) {
            Foot.LiftM = std::max(
                Foot.SettleHeightM * SettleHeight(Foot.SettleProgress, Settings.SettleLiftFraction),
                -SupportHeightM
            );
            Foot.LiftVelocityMps = Foot.SettleHeightM *
                SettleHeightRate(Foot.SettleProgress, Settings.SettleLiftFraction) / Foot.SettleDurationSec;
        } else {
            core::Vec3 Lift{0.0f, Foot.LiftM, 0.0f};
            core::Vec3 LiftVelocity{0.0f, Foot.LiftVelocityMps, 0.0f};
            const bool BelowFloor = Frame.Grounded && SupportHeightM + Foot.LiftM < 0.0f;
            const f32 LiftRateHalfLifeSec = BelowFloor ? Settings.OutOfFloorHalfLifeSec : Settings.LiftHalfLifeSec;
            DampSpring(Lift, LiftVelocity, core::Vec3{0.0f, LiftGoalM, 0.0f}, LiftRateHalfLifeSec, Frame.DeltaSec);
            Foot.LiftM = std::max(0.0f, Lift.y);
            Foot.LiftVelocityMps = LiftVelocity.y;
        }
        const core::WorldPosition64 ShownWorld =
            Foot.Locked ? Foot.LockWorld : AnimatedWorld.Translated(Foot.ReleaseOffsetM);
        Foot.ShownVelocityMps =
            Foot.HasPrevious ? PlanarOffset(ShownWorld, Foot.PreviousShownWorld) / Frame.DeltaSec : core::Vec3{0.0f};
        Foot.PreviousShownWorld = ShownWorld;
        Foot.PreviousAnimatedWorld = AnimatedWorld;
        Foot.PreviousHeightM = SupportHeightM;
        Foot.HasPrevious = true;
        // The clip keeps sweeping a foot pinned by a late stop, toes up: standing, it sets the foot flat instead.
        const f32 FlattenGoal = Foot.Locked && BodyStanding && HasBall ? 1.0f : 0.0f;
        Foot.FlattenWeight =
            glm::mix(FlattenGoal, Foot.FlattenWeight, std::exp2(-Frame.DeltaSec / Settings.FlattenHalfLifeSec));
    }

    const bool Flattens = HasBall && Foot.FlattenWeight > 1e-3f;
    if (!Foot.Locked && !Flattens && glm::length(Foot.ReleaseOffsetM) < 1e-4f && Foot.LiftM < 1e-4f) {
        return;
    }
    // Moving the ankle by the support point's offset keeps the foot's orientation, so the ball lands on the pin.
    core::Vec3 Offset = Foot.ReleaseOffsetM;
    if (Foot.Locked) {
        Offset = PlanarOffset(Foot.LockWorld, AnimatedWorld);
        Offset.y = static_cast<f32>(Foot.LockFloorWorldY - FloorWorldY);
    }
    Offset.y += Foot.LiftM;
    const core::WorldPosition64 AnkleWorld = ModelToWorld(Frame, AnkleModel).Translated(Offset);
    core::Vec3 AnkleTarget = WorldToModel(Frame, AnkleWorld);
    core::Quat FootRotation = core::ExtractRotation(ModelMatrices[static_cast<usize>(Leg.Foot)]);
    if (Flattens) {
        const core::Vec3 AnkleToBall = SupportModel - AnkleModel;
        const core::Quat Flat = glm::slerp(
            core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
            FlatFootRotation(Skeleton, Leg, AnkleToBall),
            std::min(1.0f, Foot.FlattenWeight)
        );
        // Turning about the ball keeps it on its pin, at the height it was planted at however the clip lifts it.
        core::Vec3 BallTarget = AnkleTarget + AnkleToBall;
        BallTarget.y -= std::min(1.0f, Foot.FlattenWeight) * std::max(0.0f, SupportHeightM - Foot.LockHeightM);
        AnkleTarget = BallTarget - (Flat * AnkleToBall);
        FootRotation = Flat * FootRotation;
    }
    if (Foot.Locked && BodyStanding) {
        // How much lower the hips must be for the leg to reach the pin (negative: how much higher they may be).
        const core::Vec3 Thigh = JointModelPosition(ModelMatrices, Leg.Thigh);
        const core::Vec3 Calf = JointModelPosition(ModelMatrices, Leg.Calf);
        const f32 ReachM = (glm::distance(Thigh, Calf) + glm::distance(Calf, AnkleModel)) * Settings.PinnedReachRatio;
        const f32 PlanarM = std::hypot(AnkleTarget.x - Thigh.x, AnkleTarget.z - Thigh.z);
        OutHipsDropM = (Thigh.y - AnkleTarget.y) - std::sqrt(std::max(0.0f, (ReachM * ReachM) - (PlanarM * PlanarM)));
    }
    SolveLegTo(Skeleton, Leg, AnkleTarget, FootRotation, Pose, ModelMatrices, SkinningMatrices, VisitState);
}

// Standing still with both feet planted: lifts the foot that is farther from its standing pose, so that a wide stance
// left by a stop closes in steps.
void StartSettlingStep(
    const FootLockComponent& Settings,
    const LocomotionFrameInfo& Frame,
    LocomotionAdjustmentState& State
) {
    if (!(Frame.DeltaSec > 0.0f)) {
        return;
    }
    const bool Standing = Frame.Grounded && !Frame.UsesClipContacts && State.HasPreviousVelocity &&
        glm::length(State.PreviousVelocityMps) < Settings.StandingSpeedMps;
    State.StandingSec = Standing ? State.StandingSec + Frame.DeltaSec : 0.0f;
    if (!Standing) {
        State.LeftFoot.Settling = false;
        State.RightFoot.Settling = false;
    }
    if (State.StandingSec < Settings.SettleDelaySec || !State.LeftFoot.Locked || !State.RightFoot.Locked ||
        !(Settings.SettleStepDistanceM > 0.0f)) {
        return;
    }
    const core::Vec3 LeftOffset = PlanarOffset(State.LeftFoot.LockWorld, State.LeftFoot.PreviousAnimatedWorld);
    const core::Vec3 RightOffset = PlanarOffset(State.RightFoot.LockWorld, State.RightFoot.PreviousAnimatedWorld);
    const bool StepLeft = glm::length(LeftOffset) >= glm::length(RightOffset);
    const core::Vec3& Offset = StepLeft ? LeftOffset : RightOffset;
    if (glm::length(Offset) <= Settings.SettleStepDistanceM) {
        return;
    }
    FootLockFootState& Foot = StepLeft ? State.LeftFoot : State.RightFoot;
    Foot.Settling = true;
    Foot.Locked = false;
    Foot.ReleaseOffsetM = Offset;
    Foot.ReleaseVelocityMps = core::Vec3{0.0f};
    Foot.SettleProgress = 0.0f;
}

// Moves the hips by HipsOffset (model space) with the feet where they are, bends the spine forward and, with HeadUpRad,
// lifts the head and lets the arms hang (turned back by ArmHangRatio times the bend).
void MoveHipsOverFeet(
    const asset::SkeletonAssetData& Skeleton,
    const LocomotionJointIndices& Joints,
    const core::Vec3& HipsOffset,
    f32 SpineBendRad,
    f32 HeadUpRad,
    f32 ArmHangRatio,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    std::vector<u8>& ScratchVisitState
) {
    const usize Count = std::min({Skeleton.Joints.size(), InOutLocalPoses.size(), InOutModelMatrices.size()});
    const LegJoints Left{.Thigh = Joints.LeftThigh, .Calf = Joints.LeftCalf, .Foot = Joints.LeftFoot};
    const LegJoints Right{.Thigh = Joints.RightThigh, .Calf = Joints.RightCalf, .Foot = Joints.RightFoot};
    if (!IsValidJointIndex(Joints.Hips, Count) || !HasLeg(Left, Count) || !HasLeg(Right, Count)) {
        return;
    }
    const core::Vec3 LeftAnkle = JointModelPosition(InOutModelMatrices, Left.Foot);
    const core::Vec3 RightAnkle = JointModelPosition(InOutModelMatrices, Right.Foot);
    const auto HipsIndex = static_cast<usize>(Joints.Hips);
    core::Vec3 LocalDrop = HipsOffset;
    if (const i32 Parent = Skeleton.Joints[HipsIndex].ParentIndex; IsValidJointIndex(Parent, Count)) {
        LocalDrop = glm::inverse(core::Mat3{InOutModelMatrices[static_cast<usize>(Parent)]}) * LocalDrop;
    }
    InOutLocalPoses[HipsIndex].Translation += LocalDrop;
    RotateJointInModelSpace(Skeleton, Joints.Spine, glm::angleAxis(SpineBendRad, LeftAxis), InOutLocalPoses);
    const core::Vec3 SideAxis = LeftAxis;
    if (HeadUpRad != 0.0f) {
        const core::Quat Arms = glm::angleAxis(-SpineBendRad * ArmHangRatio, SideAxis);
        for (const i32 Arm : {Joints.LeftUpperArm, Joints.RightUpperArm}) {
            if (IsValidJointIndex(Arm, Count)) {
                RotateJointInModelSpace(Skeleton, Arm, Arms, InOutLocalPoses);
            }
        }
        if (IsValidJointIndex(Joints.Neck, Count)) {
            RotateJointInModelSpace(Skeleton, Joints.Neck, glm::angleAxis(-HeadUpRad, SideAxis), InOutLocalPoses);
        }
    }
    ComputeModelAndSkinningMatrices(
        Skeleton,
        InOutLocalPoses,
        InOutModelMatrices,
        InOutSkinningMatrices,
        ScratchVisitState
    );
    SolveLegTo(
        Skeleton,
        Left,
        LeftAnkle,
        InOutLocalPoses,
        InOutModelMatrices,
        InOutSkinningMatrices,
        ScratchVisitState
    );
    SolveLegTo(
        Skeleton,
        Right,
        RightAnkle,
        InOutLocalPoses,
        InOutModelMatrices,
        InOutSkinningMatrices,
        ScratchVisitState
    );
}

}  // namespace

void TrackLocomotionVelocity(
    const LocomotionFrameInfo& Frame,
    LocomotionAdjustmentState& State,
    core::Vec3& OutVelocityMps,
    core::Vec3& OutAccelerationMps2
) {
    OutAccelerationMps2 = core::Vec3{0.0f};
    if (!(Frame.DeltaSec > 0.0f)) {
        OutVelocityMps = State.PreviousVelocityMps;
        return;
    }
    OutVelocityMps = core::Vec3{0.0f};
    if (State.HasPreviousEntity) {
        OutVelocityMps = core::Vec3{Frame.EntityWorldPosition.OffsetFrom(State.PreviousEntityWorld)} / Frame.DeltaSec;
        if (!std::isfinite(OutVelocityMps.x) || glm::length(OutVelocityMps) > TeleportSpeedMps) {
            ResetLocomotionAdjustment(State);
            OutVelocityMps = core::Vec3{0.0f};
        } else if (State.HasPreviousVelocity) {
            OutAccelerationMps2 = (OutVelocityMps - State.PreviousVelocityMps) / Frame.DeltaSec;
        }
        State.PreviousVelocityMps = OutVelocityMps;
        State.HasPreviousVelocity = State.HasPreviousEntity;
    }
    State.PreviousEntityWorld = Frame.EntityWorldPosition;
    State.HasPreviousEntity = true;
}

namespace {

// Lean toward the hill the character climbs, in its frame: x toward its right, y forward.
core::Vec2 UphillLeanRad(
    const LocomotionLeanComponent& Settings,
    const LocomotionFrameInfo& Frame,
    const core::Vec3& GroundVelocityMps,
    LocomotionAdjustmentState& State
) {
    State.ClimbVelocityMps =
        glm::mix(GroundVelocityMps, State.ClimbVelocityMps, std::exp2(-Frame.DeltaSec / Settings.UphillHalfLifeSec));
    const core::Vec3 Local = glm::inverse(Frame.EntityWorldRotation) * State.ClimbVelocityMps;
    const f32 SpeedMps = std::hypot(Local.x, Local.z);
    if (!(Local.y > 0.0f) || !(SpeedMps > 1e-3f)) {
        return core::Vec2{0.0f};
    }
    const f32 SlopeRad = std::min(std::atan2(Local.y, SpeedMps), core::ToRadians(Settings.MaxUphillDeg).Value);
    const f32 LeanRad = SlopeRad * Settings.UphillFraction * std::min(1.0f, SpeedMps / Settings.UphillFullSpeedMps);
    return core::Vec2{glm::dot(Local, core::Axis::Right), glm::dot(Local, core::Axis::Forward)} * (LeanRad / SpeedMps);
}

// Turns the hips (and with them the whole body) by ModelTilt about the point on the model floor under them.
void TiltBodyAboutFloor(
    const asset::SkeletonAssetData& Skeleton,
    i32 HipsIndex,
    const core::Quat& ModelTilt,
    std::vector<JointLocalTransform>& Pose
) noexcept {
    const usize Count = std::min(Skeleton.Joints.size(), Pose.size());
    core::Vec3 HipsModel = Pose[static_cast<usize>(HipsIndex)].Translation;
    core::Quat ParentRotation{1.0f, 0.0f, 0.0f, 0.0f};
    i32 Parent = Skeleton.Joints[static_cast<usize>(HipsIndex)].ParentIndex;
    usize Hops = 0;
    while (IsValidJointIndex(Parent, Count) && Hops < Count) {
        const JointLocalTransform& Local = Pose[static_cast<usize>(Parent)];
        HipsModel = Local.Translation + (Local.Rotation * HipsModel);
        ParentRotation = Local.Rotation * ParentRotation;
        Parent = Skeleton.Joints[static_cast<usize>(Parent)].ParentIndex;
        ++Hops;
    }
    const core::Vec3 Pivot{HipsModel.x, 0.0f, HipsModel.z};
    const core::Vec3 Moved = Pivot + (ModelTilt * (HipsModel - Pivot));
    Pose[static_cast<usize>(HipsIndex)].Translation += glm::inverse(ParentRotation) * (Moved - HipsModel);
    RotateJointInModelSpace(Skeleton, HipsIndex, ModelTilt, Pose);
}

}  // namespace

void ApplyLocomotionLean(
    const asset::SkeletonAssetData& Skeleton,
    const LocomotionJointIndices& Joints,
    const LocomotionLeanComponent& Settings,
    const LocomotionFrameInfo& Frame,
    const core::Vec3& VelocityMps,
    const core::Vec3& AccelerationMps2,
    LocomotionAdjustmentState& State,
    std::vector<JointLocalTransform>& InOutLocalPoses
) {
    const usize Count = std::min(Skeleton.Joints.size(), InOutLocalPoses.size());
    if (!IsValidJointIndex(Joints.Spine, Count)) {
        return;
    }
    if (Frame.DeltaSec > 0.0f) {
        // Character frame: core::Axis (AGENTS.md rule `axis-convention`).
        const core::Vec3 Local = glm::inverse(Frame.EntityWorldRotation) * AccelerationMps2;
        const f32 MaxLeanRad = std::abs(core::ToRadians(Settings.MaxLeanDeg).Value);
        const f32 RadPerMps2 = core::ToRadians(core::Degrees{Settings.LeanDegPerMps2}).Value;
        // A captured turn already leans into its own steps.
        const bool Leans = Frame.Grounded && !Frame.UsesClipContacts;
        const core::Vec2 UphillRad = UphillLeanRad(Settings, Frame, Leans ? VelocityMps : core::Vec3{0.0f}, State);
        const f32 RightMps2 = glm::dot(Local, core::Axis::Right);
        const f32 ForwardMps2 = glm::dot(Local, core::Axis::Forward);
        const f32 TargetRightRad = Leans ? std::clamp(RightMps2 * RadPerMps2, -MaxLeanRad, MaxLeanRad) : 0.0f;
        const f32 TargetForwardRad = Leans ? std::clamp(ForwardMps2 * RadPerMps2, -MaxLeanRad, MaxLeanRad) : 0.0f;
        core::Vec3 Lean{State.LeanRad.x, State.LeanRad.y, 0.0f};
        core::Vec3 Velocity{State.LeanVelocityPerSec.x, State.LeanVelocityPerSec.y, 0.0f};
        DampSpring(
            Lean,
            Velocity,
            core::Vec3{TargetRightRad + UphillRad.x, TargetForwardRad + UphillRad.y, 0.0f},
            Settings.LeanHalfLifeSec,
            Frame.DeltaSec
        );
        State.LeanRad = core::Vec2{Lean.x, Lean.y};
        State.LeanVelocityPerSec = core::Vec2{Velocity.x, Velocity.y};
    }
    if (std::abs(State.LeanRad.x) < 1e-5f && std::abs(State.LeanRad.y) < 1e-5f) {
        return;
    }
    // Rotating about the forward axis by a positive angle tips up toward the right; about the left axis, toward
    // forward.
    const f32 BodyShare = IsValidJointIndex(Joints.Hips, Count) ? std::clamp(Settings.BodyFraction, 0.0f, 1.0f) : 0.0f;
    if (BodyShare > 0.0f) {
        TiltBodyAboutFloor(
            Skeleton,
            Joints.Hips,
            glm::angleAxis(State.LeanRad.x * BodyShare, core::Axis::Forward),
            InOutLocalPoses
        );
    }
    const core::Quat Lean = glm::angleAxis(State.LeanRad.x * (1.0f - BodyShare), core::Axis::Forward) *
        glm::angleAxis(State.LeanRad.y, LeftAxis);
    const core::Quat Identity{1.0f, 0.0f, 0.0f, 0.0f};
    const bool HasChest = IsValidJointIndex(Joints.Chest, Count) && Joints.Chest != Joints.Spine;
    const f32 SpineShare = HasChest ? Settings.SpineFraction : 1.0f;
    RotateJointInModelSpace(Skeleton, Joints.Spine, core::SlerpShortest(Identity, Lean, SpineShare), InOutLocalPoses);
    if (HasChest) {
        RotateJointInModelSpace(
            Skeleton,
            Joints.Chest,
            core::SlerpShortest(Identity, Lean, 1.0f - SpineShare),
            InOutLocalPoses
        );
    }
}

void ApplyLandingAbsorption(
    const asset::SkeletonAssetData& Skeleton,
    const LocomotionJointIndices& Joints,
    const LandingAbsorptionComponent& Settings,
    const LocomotionFrameInfo& Frame,
    const core::Vec3& VelocityMps,
    LocomotionAdjustmentState& State,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    std::vector<u8>& ScratchVisitState
) {
    if (Frame.DeltaSec > 0.0f) {
        if (!Frame.Grounded) {
            State.Airborne = true;
            State.FallSpeedMps = std::max(0.0f, -VelocityMps.y);
        } else if (State.Airborne) {
            State.Airborne = false;
            // A critically damped spring kicked at speed v peaks at v / (e * damping): cap v so the drop stays in
            // range.
            const f32 HalfLifeSec = Settings.RecoverHalfLifeSec;
            const f32 DampingPerSec = 2.0f * std::numbers::ln2_v<f32> / HalfLifeSec;
            const f32 MaxKickMps = Settings.MaxDropM * std::numbers::e_v<f32> * DampingPerSec;
            const f32 Running =
                std::clamp(std::hypot(VelocityMps.x, VelocityMps.z) / Settings.RunningSpeedMps, 0.0f, 1.0f);
            const f32 KickMps = std::min(State.FallSpeedMps * Settings.FallSpeedFraction, MaxKickMps);
            const f32 Hard = std::clamp(2.0f * State.FallSpeedMps / Settings.HardLandingSpeedMps - 1.0f, 0.0f, 1.0f);
            State.LandingDropVelocityMps = -KickMps * std::lerp(1.0f, Settings.RunningScale, Running * (1.0f - Hard));
            State.FallSpeedMps = 0.0f;
        }
        core::Vec3 Drop{0.0f, State.LandingDropM, 0.0f};
        core::Vec3 DropVelocity{0.0f, State.LandingDropVelocityMps, 0.0f};
        DecaySpring(Drop, DropVelocity, Settings.RecoverHalfLifeSec, Frame.DeltaSec);
        State.LandingDropM = Frame.Grounded ? Drop.y : 0.0f;
        State.LandingDropVelocityMps = Frame.Grounded ? DropVelocity.y : 0.0f;
    }
    if (std::abs(State.LandingDropM) < 1e-4f) {
        return;
    }
    MoveHipsOverFeet(
        Skeleton,
        Joints,
        core::Vec3{0.0f, State.LandingDropM, 0.0f} * SafeInverseScale(Frame.EntityWorldScale),
        core::ToRadians(Settings.SpineBendDegPerM).Value * -State.LandingDropM,
        0.0f,
        0.0f,
        InOutLocalPoses,
        InOutModelMatrices,
        InOutSkinningMatrices,
        ScratchVisitState
    );
}

void ApplyCrouchPose(
    const asset::SkeletonAssetData& Skeleton,
    const LocomotionJointIndices& Joints,
    const CrouchPoseComponent& Settings,
    const LocomotionFrameInfo& Frame,
    LocomotionAdjustmentState& State,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    std::vector<u8>& ScratchVisitState
) {
    if (Frame.DeltaSec > 0.0f) {
        core::Vec3 Crouch{State.Crouch, 0.0f, 0.0f};
        core::Vec3 Velocity{State.CrouchVelocityPerSec, 0.0f, 0.0f};
        const f32 Target = (Frame.Crouching && Frame.Grounded) ? 1.0f : 0.0f;
        DampSpring(Crouch, Velocity, core::Vec3{Target, 0.0f, 0.0f}, Settings.HalfLifeSec, Frame.DeltaSec);
        State.Crouch = Crouch.x;
        State.CrouchVelocityPerSec = Velocity.x;
    }
    if (State.Crouch < 1e-3f) {
        return;
    }
    const f32 BendRad = core::ToRadians(Settings.SpineBendDeg).Value * State.Crouch;
    // On stairs and slopes the ground already bends the knees: the crouch only adds what is missing.
    const f32 GroundDropM = -State.PelvisOffsetM * std::abs(Frame.EntityWorldScale.y);
    const f32 HipsDropM = std::max(0.0f, Settings.HipsDropM - std::max(0.0f, GroundDropM));
    MoveHipsOverFeet(
        Skeleton,
        Joints,
        (core::Axis::Up * -HipsDropM - core::Axis::Forward * Settings.HipsBackM) * State.Crouch *
            SafeInverseScale(Frame.EntityWorldScale),
        BendRad,
        BendRad * Settings.HeadUpFraction,
        Settings.ArmHangRatio,
        InOutLocalPoses,
        InOutModelMatrices,
        InOutSkinningMatrices,
        ScratchVisitState
    );
}

void ApplyStrideWarping(
    const asset::SkeletonAssetData& Skeleton,
    const LocomotionJointIndices& Joints,
    const StrideWarpingComponent& Settings,
    const LocomotionFrameInfo& Frame,
    const core::Vec3& VelocityMps,
    const core::Vec2& ClipVelocityMps,
    LocomotionAdjustmentState& State,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    std::vector<u8>& ScratchVisitState
) {
    const usize Count = std::min({Skeleton.Joints.size(), InOutLocalPoses.size(), InOutModelMatrices.size()});
    const f32 ClipSpeedMps = glm::length(ClipVelocityMps);
    if (!Frame.Grounded || !IsValidJointIndex(Joints.Hips, Count) || !(ClipSpeedMps > 0.1f)) {
        State.StrideRatio = 1.0f;
        return;
    }
    const core::Vec3 LocalVelocity =
        (glm::inverse(Frame.EntityWorldRotation) * VelocityMps) * SafeInverseScale(Frame.EntityWorldScale);
    const core::Vec2 Planar{LocalVelocity.x, LocalVelocity.z};
    const f32 SpeedMps = glm::length(Planar);
    const core::Vec3 ClipDirection{ClipVelocityMps.x / ClipSpeedMps, 0.0f, ClipVelocityMps.y / ClipSpeedMps};
    core::Vec3 Direction = ClipDirection;
    f32 TargetRatio = 1.0f;
    if (SpeedMps >= Settings.MinSpeedMps && SpeedMps > 0.0f) {
        const f32 MinRatio = std::max(0.1f, std::min(Settings.MinStrideRatio, Settings.MaxStrideRatio));
        const f32 MaxRatio = std::max(MinRatio, Settings.MaxStrideRatio);
        TargetRatio = std::clamp(SpeedMps / ClipSpeedMps, MinRatio, MaxRatio);
        Direction = core::Vec3{Planar.x / SpeedMps, 0.0f, Planar.y / SpeedMps};
    }
    // Each stair stops the capsule for a moment: the feet must not jump with it.
    State.StrideRatio =
        std::lerp(TargetRatio, State.StrideRatio, std::exp2(-std::max(0.0f, Frame.DeltaSec) / Settings.HalfLifeSec));
    const f32 Ratio = State.StrideRatio;
    if (std::abs(Ratio - 1.0f) < 0.01f && glm::dot(Direction, ClipDirection) > 0.9999f) {
        return;
    }
    const core::Vec3 Hips = JointModelPosition(InOutModelMatrices, Joints.Hips);
    const std::array<LegJoints, 2> Legs = {{
        {.Thigh = Joints.LeftThigh, .Calf = Joints.LeftCalf, .Foot = Joints.LeftFoot},
        {.Thigh = Joints.RightThigh, .Calf = Joints.RightCalf, .Foot = Joints.RightFoot},
    }};
    for (const LegJoints& Leg : Legs) {
        if (!HasLeg(Leg, Count)) {
            continue;
        }
        const core::Vec3 Foot = JointModelPosition(InOutModelMatrices, Leg.Foot);
        const f32 Along = glm::dot(Foot - Hips, ClipDirection);
        const core::Vec3 Target = Foot + (Direction * Ratio - ClipDirection) * Along;
        SolveLegTo(
            Skeleton,
            Leg,
            Target,
            InOutLocalPoses,
            InOutModelMatrices,
            InOutSkinningMatrices,
            ScratchVisitState
        );
    }
}

void ApplyFootLock(
    const asset::SkeletonAssetData& Skeleton,
    const LocomotionJointIndices& Joints,
    const FootLockComponent& Settings,
    const LocomotionFrameInfo& Frame,
    LocomotionAdjustmentState& State,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices,
    std::vector<u8>& ScratchVisitState
) {
    const usize Count = std::min({Skeleton.Joints.size(), InOutLocalPoses.size(), InOutModelMatrices.size()});
    const LegJoints Left{
        .Thigh = Joints.LeftThigh,
        .Calf = Joints.LeftCalf,
        .Foot = Joints.LeftFoot,
        .Toes = Joints.LeftToes
    };
    const LegJoints Right{
        .Thigh = Joints.RightThigh,
        .Calf = Joints.RightCalf,
        .Foot = Joints.RightFoot,
        .Toes = Joints.RightToes
    };
    StartSettlingStep(Settings, Frame, State);
    const bool BodyStanding = Frame.Grounded && !Frame.UsesClipContacts && State.HasPreviousVelocity &&
        glm::length(State.PreviousVelocityMps) < Settings.StandingSpeedMps;
    if (State.PinnedHipsDropM > 1e-4f) {
        MoveHipsOverFeet(
            Skeleton,
            Joints,
            core::Vec3{0.0f, -State.PinnedHipsDropM, 0.0f},
            0.0f,
            0.0f,
            0.0f,
            InOutLocalPoses,
            InOutModelMatrices,
            InOutSkinningMatrices,
            ScratchVisitState
        );
    }
    std::array<f32, 2> HipsDropM{std::numeric_limits<f32>::lowest(), std::numeric_limits<f32>::lowest()};
    if (HasLeg(Left, Count)) {
        UpdateFootLock(
            Skeleton,
            Left,
            Settings,
            Frame,
            0,
            BodyStanding,
            State.RightFoot.Locked,
            State.LeftFoot,
            InOutLocalPoses,
            InOutModelMatrices,
            InOutSkinningMatrices,
            ScratchVisitState,
            HipsDropM[0]
        );
    }
    if (HasLeg(Right, Count)) {
        UpdateFootLock(
            Skeleton,
            Right,
            Settings,
            Frame,
            1,
            BodyStanding,
            State.LeftFoot.Locked,
            State.RightFoot,
            InOutLocalPoses,
            InOutModelMatrices,
            InOutSkinningMatrices,
            ScratchVisitState,
            HipsDropM[1]
        );
    }
    if (Frame.DeltaSec > 0.0f) {
        // Measured with this tick's drop applied, so the goal is that drop plus what the farthest pin still needs.
        const f32 NeededM = State.PinnedHipsDropM + std::max(HipsDropM[0], HipsDropM[1]);
        const f32 GoalM = BodyStanding ? std::max(0.0f, NeededM) : 0.0f;
        core::Vec3 Drop{0.0f, State.PinnedHipsDropM, 0.0f};
        core::Vec3 Velocity{0.0f, State.PinnedHipsDropVelocityMps, 0.0f};
        DampSpring(Drop, Velocity, core::Vec3{0.0f, GoalM, 0.0f}, Settings.PinnedHipsHalfLifeSec, Frame.DeltaSec);
        State.PinnedHipsDropM = std::max(0.0f, Drop.y);
        State.PinnedHipsDropVelocityMps = Velocity.y;
    }
}

const core::TypeDescriptor& FootLockComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<FootLockComponent>("FootLock", "Pins planted feet in the world until the clip lifts them")
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field("Enabled", &FootLockComponent::Enabled, core::FieldFlags::Default, "Lock planted feet")
            .Field(
                "BallContactHeightM",
                &FootLockComponent::BallContactHeightM,
                core::FieldFlags::Default,
                "A foot counts as planted while its ball (toe joint) is at most this high above the ground under it"
            )
            .Field(
                "ContactHeightM",
                &FootLockComponent::ContactHeightM,
                core::FieldFlags::Default,
                "The same limit for the ankle, on rigs without toe joints"
            )
            .Field(
                "ContactSpeedMps",
                &FootLockComponent::ContactSpeedMps,
                core::FieldFlags::Default,
                "...and the clip moves it slower than this in the world"
            )
            .Field(
                "UnlockDistanceM",
                &FootLockComponent::UnlockDistanceM,
                core::FieldFlags::Default,
                "Release a pinned foot once the clip's foot is this far from the pin"
            )
            .Field(
                "ReleaseHalfLifeSec",
                &FootLockComponent::ReleaseHalfLifeSec,
                core::FieldFlags::Default,
                "After release, the gap back to the clip's foot halves every this many seconds"
            )
            .Field(
                "SwingClearanceM",
                &FootLockComponent::SwingClearanceM,
                core::FieldFlags::Default,
                "A foot moving fast over the ground is raised to at least this height"
            )
            .Field(
                "SettleStepDistanceM",
                &FootLockComponent::SettleStepDistanceM,
                core::FieldFlags::Default,
                "After a stop, a foot farther than this from the standing pose steps back to it (0 = stays)"
            )
            .Field(
                "LockedSpeedRatio",
                &FootLockComponent::LockedSpeedRatio,
                core::FieldFlags::Default,
                "A pinned foot stays pinned up to this many times ContactSpeedMps"
            )
            .AtLeast(1.0)
            .Field(
                "ClipContactReachRatio",
                &FootLockComponent::ClipContactReachRatio,
                core::FieldFlags::Default,
                "UnlockDistanceM grows by this while the clip itself says which feet stand (a turn-around)"
            )
            .AtLeast(1.0)
            .Field(
                "FullSwingSpeedRatio",
                &FootLockComponent::FullSwingSpeedRatio,
                core::FieldFlags::Default,
                "A free foot gets its whole SwingClearanceM at this many times ContactSpeedMps"
            )
            .AtLeast(1.01)
            .Field(
                "LiftHalfLifeSec",
                &FootLockComponent::LiftHalfLifeSec,
                core::FieldFlags::Default,
                "Half-life of the spring that raises and lowers a swinging foot"
            )
            .AtLeast(0.001)
            .Field(
                "OutOfFloorHalfLifeSec",
                &FootLockComponent::OutOfFloorHalfLifeSec,
                core::FieldFlags::Default,
                "The same for a foot under the floor, which rises out of it faster"
            )
            .AtLeast(0.001)
            .Field(
                "LiftLookaheadSec",
                &FootLockComponent::LiftLookaheadSec,
                core::FieldFlags::Default,
                "The lift answers the height a sinking foot will have this much later"
            )
            .AtLeast(0.0)
            .Field(
                "StandingSpeedMps",
                &FootLockComponent::StandingSpeedMps,
                core::FieldFlags::Default,
                "Below this speed the body stands: planted feet stay and settle"
            )
            .AtLeast(0.0)
            .Field(
                "SettleDelaySec",
                &FootLockComponent::SettleDelaySec,
                core::FieldFlags::Default,
                "The settling step starts once the character stood this long"
            )
            .AtLeast(0.0)
            .Field(
                "SettleBaseSec",
                &FootLockComponent::SettleBaseSec,
                core::FieldFlags::Default,
                "Time of a settling step, before the part that grows with its length"
            )
            .AtLeast(0.01)
            .Field(
                "SettleSecPerM",
                &FootLockComponent::SettleSecPerM,
                core::FieldFlags::Default,
                "Time a settling step takes more per metre it travels"
            )
            .AtLeast(0.0)
            .Field(
                "SettleLiftFraction",
                &FootLockComponent::SettleLiftFraction,
                core::FieldFlags::Default,
                "Share of a settling step the foot rises for, and lands for"
            )
            .Range(0.01, 0.5)
            .Field(
                "SettleTravelStartFraction",
                &FootLockComponent::SettleTravelStartFraction,
                core::FieldFlags::Default,
                "Share of a settling step done before the foot starts to travel"
            )
            .Range(0.0, 0.9)
            .Field(
                "FlattenHalfLifeSec",
                &FootLockComponent::FlattenHalfLifeSec,
                core::FieldFlags::Default,
                "Half-life a foot pinned while the body stands turns flat with"
            )
            .AtLeast(0.001)
            .Field(
                "PinnedReachRatio",
                &FootLockComponent::PinnedReachRatio,
                core::FieldFlags::Default,
                "The hips sink so a leg reaching such a foot keeps this share of its length"
            )
            .Range(0.5, 1.0)
            .Field(
                "PinnedHipsHalfLifeSec",
                &FootLockComponent::PinnedHipsHalfLifeSec,
                core::FieldFlags::Default,
                "Half-life of that sinking"
            )
            .AtLeast(0.001)
            .Field(
                "PinStopHalfLifeSec",
                &FootLockComponent::PinStopHalfLifeSec,
                core::FieldFlags::Default,
                "A foot caught while still moving comes to rest with this half-life"
            )
            .AtLeast(0.001)
            .Field(
                "MinStanceSec",
                &FootLockComponent::MinStanceSec,
                core::FieldFlags::Default,
                "A foot that just landed stands at least this long across a motion matching jump"
            )
            .AtLeast(0.0)
            .Field(
                "JumpHoldSec",
                &FootLockComponent::JumpHoldSec,
                core::FieldFlags::Default,
                "A foot planted longer stays this long after such a jump while the other foot stands"
            )
            .AtLeast(0.0)
            .Field(
                "JumpHoldReachM",
                &FootLockComponent::JumpHoldReachM,
                core::FieldFlags::Default,
                "...and while the clip's foot is closer than this to the pin"
            )
            .AtLeast(0.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& LocomotionLeanComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LocomotionLeanComponent>(
            "LocomotionLean",
            "Tilts the spine into the character's horizontal acceleration and into the hill it climbs"
        )
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field("Enabled", &LocomotionLeanComponent::Enabled, core::FieldFlags::Default, "Lean into acceleration")
            .Field(
                "LeanDegPerMps2",
                &LocomotionLeanComponent::LeanDegPerMps2,
                core::FieldFlags::Default,
                "Lean angle per m/s^2 of horizontal acceleration"
            )
            .Field(
                "MaxLeanDeg",
                &LocomotionLeanComponent::MaxLeanDeg,
                core::FieldFlags::Default,
                "Largest lean into an acceleration"
            )
            .Field(
                "UphillFraction",
                &LocomotionLeanComponent::UphillFraction,
                core::FieldFlags::Default,
                "Share of the steepness of a climb added as lean toward it"
            )
            .Field(
                "LeanHalfLifeSec",
                &LocomotionLeanComponent::LeanHalfLifeSec,
                core::FieldFlags::Default,
                "Half-life of the spring that follows the target lean"
            )
            .Field(
                "SpineFraction",
                &LocomotionLeanComponent::SpineFraction,
                core::FieldFlags::Default,
                "Share of the lean on the lower spine; the chest takes the rest"
            )
            .Range(0.0, 1.0)
            .Field(
                "BodyFraction",
                &LocomotionLeanComponent::BodyFraction,
                core::FieldFlags::Default,
                "Share of the lean into a turn that tilts the whole body about its feet; the spine bends the rest"
            )
            .Range(0.0, 1.0)
            .Field(
                "UphillHalfLifeSec",
                &LocomotionLeanComponent::UphillHalfLifeSec,
                core::FieldFlags::Default,
                "Half-life of the average over the steps that measures how steep a climb is"
            )
            .AtLeast(0.001)
            .Field(
                "MaxUphillDeg",
                &LocomotionLeanComponent::MaxUphillDeg,
                core::FieldFlags::Default,
                "Steepest climb the uphill lean answers"
            )
            .Field(
                "UphillFullSpeedMps",
                &LocomotionLeanComponent::UphillFullSpeedMps,
                core::FieldFlags::Default,
                "The uphill lean grows with the speed up to this one"
            )
            .AtLeast(0.01)
            .Build();
    return Description;
}

const core::TypeDescriptor& CrouchPoseComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<CrouchPoseComponent>("CrouchPose", "Crouches over bent knees on top of any grounded clip")
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field("Enabled", &CrouchPoseComponent::Enabled, core::FieldFlags::Default, "Show the crouch")
            .Field("HipsDropM", &CrouchPoseComponent::HipsDropM, core::FieldFlags::Default, "How far the hips sink")
            .Field(
                "HipsBackM",
                &CrouchPoseComponent::HipsBackM,
                core::FieldFlags::Default,
                "How far the hips move back to keep the balance"
            )
            .Field(
                "SpineBendDeg",
                &CrouchPoseComponent::SpineBendDeg,
                core::FieldFlags::Default,
                "Forward bend of the spine"
            )
            .Field(
                "HeadUpFraction",
                &CrouchPoseComponent::HeadUpFraction,
                core::FieldFlags::Default,
                "Share of the spine bend the neck takes back to look ahead"
            )
            .Field(
                "HalfLifeSec",
                &CrouchPoseComponent::HalfLifeSec,
                core::FieldFlags::Default,
                "Half of the way down (or up) is done after this many seconds"
            )
            .Field(
                "ArmHangRatio",
                &CrouchPoseComponent::ArmHangRatio,
                core::FieldFlags::Default,
                "The arms turn back by this many times the spine bend: above 1 they hang ahead of the back"
            )
            .AtLeast(0.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& LandingAbsorptionComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LandingAbsorptionComponent>(
            "LandingAbsorption",
            "Sinks the hips into the knees after a fall and springs them back up"
        )
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field("Enabled", &LandingAbsorptionComponent::Enabled, core::FieldFlags::Default, "Absorb landings")
            .Field(
                "FallSpeedFraction",
                &LandingAbsorptionComponent::FallSpeedFraction,
                core::FieldFlags::Default,
                "Share of the fall speed the hips keep at touchdown"
            )
            .Field(
                "RunningSpeedMps",
                &LandingAbsorptionComponent::RunningSpeedMps,
                core::FieldFlags::Default,
                "Planar speed at which the drop has shrunk to RunningScale"
            )
            .AtLeast(0.1)
            .Field(
                "RunningScale",
                &LandingAbsorptionComponent::RunningScale,
                core::FieldFlags::Default,
                "Scale of the drop when landing at RunningSpeedMps or faster"
            )
            .Field(
                "HardLandingSpeedMps",
                &LandingAbsorptionComponent::HardLandingSpeedMps,
                core::FieldFlags::Default,
                "Hard landing speed"
            )
            .AtLeast(0.1)
            .Field("MaxDropM", &LandingAbsorptionComponent::MaxDropM, core::FieldFlags::Default, "Largest hips drop")
            .AtLeast(0.0)
            .Field(
                "RecoverHalfLifeSec",
                &LandingAbsorptionComponent::RecoverHalfLifeSec,
                core::FieldFlags::Default,
                "The drop halves every this many seconds once it has peaked"
            )
            .AtLeast(0.02)
            .Field(
                "SpineBendDegPerM",
                &LandingAbsorptionComponent::SpineBendDegPerM,
                core::FieldFlags::Default,
                "Forward bend of the spine per metre of drop"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& StrideWarpingComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<StrideWarpingComponent>(
            "StrideWarping",
            "Scales the stride along the travel direction to the character's real speed"
        )
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field("Enabled", &StrideWarpingComponent::Enabled, core::FieldFlags::Default, "Warp the stride")
            .Field(
                "MinStrideRatio",
                &StrideWarpingComponent::MinStrideRatio,
                core::FieldFlags::Default,
                "Smallest stride scale (character speed / clip speed)"
            )
            .Field(
                "MaxStrideRatio",
                &StrideWarpingComponent::MaxStrideRatio,
                core::FieldFlags::Default,
                "Largest stride scale (character speed / clip speed)"
            )
            .Field(
                "MinSpeedMps",
                &StrideWarpingComponent::MinSpeedMps,
                core::FieldFlags::Default,
                "Below this character speed the stride is left alone"
            )
            .Field(
                "HalfLifeSec",
                &StrideWarpingComponent::HalfLifeSec,
                core::FieldFlags::Default,
                "The stride length follows the speed with this half-life"
            )
            .AtLeast(0.001)
            .Build();
    return Description;
}

void ResetLocomotionAdjustment(LocomotionAdjustmentState& State) {
    State = LocomotionAdjustmentState{};
}

}  // namespace plana::anim
