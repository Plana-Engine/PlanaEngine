#pragma once

#include <array>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/asset/AssetTypes.h"
#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::anim {

// Pose adjustments that make clip-based locomotion follow the character's real motion. Each feature is its own
// opt-in component on a SkinnedMesh entity (settings only); what a later tick reads back lives in
// AnimatorRuntimeComponent::Locomotion. anim.adjust applies them after the base pose and before foot placement IK:
// lean, then stride warping; foot locking runs after foot placement IK.

// Pins the ball of a planted foot to the spot where it touched down until the clip lifts it (or it drifts too far),
// then springs it back onto the clip. The heel still rises and the foot pivots on its ball. Removes foot sliding left
// by blending, speed mismatch and turning.
struct FootLockComponent {
    bool Enabled = true;
    // A foot is planted while its ball (toe joint) is at most this high above the ground under it (with foot placement;
    // otherwise above the character origin)...
    f32 BallContactHeightM = 0.05f;
    // ...or, on rigs without toe joints, its ankle is at most this high...
    f32 ContactHeightM = 0.13f;
    // ...and the clip moves that point (in the world) slower than this.
    f32 ContactSpeedMps = 0.9f;
    // A planted foot is released when the clip has moved this far away from the pinned spot.
    f32 UnlockDistanceM = 0.16f;
    // After release, the distance back to the clip's foot halves every this many seconds.
    f32 ReleaseHalfLifeSec = 0.06f;
    // A foot that moves fast over the ground (a sharp turn sweeping it around) is raised to at least this height, so
    // it steps instead of sliding.
    f32 SwingClearanceM = 0.06f;
    // A character that has come to rest with a foot farther than this from its standing pose steps it back, one foot
    // at a time. 0 leaves the feet where they stopped.
    f32 SettleStepDistanceM = 0.05f;

    // A pinned foot stays pinned up to this many times ContactSpeedMps, so it does not flicker at the threshold.
    f32 LockedSpeedRatio = 1.5f;
    // A foot planted by its clip's own contacts may trail its clip pose by this many times UnlockDistanceM.
    f32 ClipContactReachRatio = 2.5f;

    // A free foot gets its whole swing clearance at this many times ContactSpeedMps; the lift follows on a short
    // spring.
    f32 FullSwingSpeedRatio = 3.0f;
    f32 LiftHalfLifeSec = 0.025f;
    // A foot under the floor rises out of it this fast: a fast foot swept through the floor (a pivot) is only a few
    // ticks low, too short for the lift spring.
    f32 OutOfFloorHalfLifeSec = 0.008f;
    // The lift answers the height a sinking foot will have this much later, or a fast swing scrapes the ground first.
    f32 LiftLookaheadSec = 0.05f;

    // Settling step after a stop: starts once the character stood still this long, takes a base time plus a time per
    // metre it travels, and lifts the foot by the swing clearance.
    f32 StandingSpeedMps = 0.1f;
    f32 SettleDelaySec = 0.1f;
    f32 SettleBaseSec = 0.24f;
    f32 SettleSecPerM = 0.6f;
    // The foot rises during the first share of the step and lands during the last; it starts to travel once mostly up
    // and arrives as it touches down.
    f32 SettleLiftFraction = 0.35f;
    f32 SettleTravelStartFraction = 0.25f;

    // A foot pinned while the body stands turns flat (and back when the body moves) with this half-life.
    f32 FlattenHalfLifeSec = 0.06f;
    // The hips sink so a leg reaching such a foot keeps this share of its length (a slightly bent knee).
    f32 PinnedReachRatio = 0.985f;
    f32 PinnedHipsHalfLifeSec = 0.05f;
    // A foot caught while still moving comes to rest with this half-life instead of stopping in one tick.
    f32 PinStopHalfLifeSec = 0.025f;

    // After a motion matching jump a foot that landed less than MinStanceSec before stays until it stood that long (a
    // sprint step stands about 0.1 s). A foot planted longer stays JumpHoldSec if the other foot stands (with both feet
    // in the air, a jump to a frame between steps, holding one only trades the drag for a hover) and while the clip's
    // foot is closer than JumpHoldReachM to the pin (a farther foot belongs to another step).
    f32 MinStanceSec = 0.1f;
    f32 JumpHoldSec = 0.1f;
    f32 JumpHoldReachM = 0.08f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Tilts the spine into the character's acceleration (turns and speed changes), like a runner leaning into a curve,
// and into the hill it climbs.
struct LocomotionLeanComponent {
    bool Enabled = true;
    // Lean per m/s^2 of horizontal acceleration, clamped to MaxLeanDeg.
    f32 LeanDegPerMps2 = 1.6f;
    core::Degrees MaxLeanDeg{9.0f};
    // The lean follows the acceleration with a spring of this half-life (filters frame-to-frame noise).
    f32 LeanHalfLifeSec = 0.12f;
    // Share of the steepness of a climb (slope or stairs) added as lean toward it.
    f32 UphillFraction = 0.35f;
    // The steepness is averaged over the steps of a staircase with this half-life, counts up to MaxUphillDeg, and the
    // lean grows with the speed up to UphillFullSpeedMps.
    f32 UphillHalfLifeSec = 0.15f;
    core::Degrees MaxUphillDeg{40.0f};
    f32 UphillFullSpeedMps = 1.0f;
    // Share of the lean taken by the lower spine; the chest takes the rest.
    f32 SpineFraction = 0.6f;
    // Share of the sideways lean (into a turn) that tilts the whole body about the floor under the hips, as a body
    // balancing on its feet does; the spine bends the rest.
    f32 BodyFraction = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Lengthens or shortens the stride along the direction of travel when the character moves faster or slower than
// the clips it plays, so feet keep pace with the ground instead of sliding.
struct StrideWarpingComponent {
    bool Enabled = true;
    // Clamp of (character speed / clip speed).
    f32 MinStrideRatio = 0.7f;
    f32 MaxStrideRatio = 1.5f;
    // Below this character speed the stride is left alone.
    f32 MinSpeedMps = 0.3f;
    // The stride length follows the speed with this half-life.
    f32 HalfLifeSec = 0.06f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Lets the knees take a landing: the hips keep sinking with part of the fall speed and spring back up, while the
// feet stay where they are.
struct LandingAbsorptionComponent {
    bool Enabled = true;
    // Share of the fall speed the hips keep at touchdown.
    f32 FallSpeedFraction = 1.0f;
    // At this planar speed or faster the drop shrinks to RunningScale, so a running landing keeps its flow.
    f32 RunningSpeedMps = 4.0f;
    f32 RunningScale = 0.5f;
    // From half this fall speed on, running shrinks the drop less; at this speed it no longer does.
    f32 HardLandingSpeedMps = 9.0f;
    // Largest hips drop.
    f32 MaxDropM = 0.32f;
    // The drop halves every this many seconds once it has peaked.
    f32 RecoverHalfLifeSec = 0.13f;
    // Forward bend of the spine per metre of drop.
    core::Degrees SpineBendDegPerM{70.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Crouches while the character's mover crouches (AnimatorRuntimeComponent::Crouching): the hips sink over bent knees,
// the back leans forward, the arms hang and the head stays up. Works on top of any grounded clip, so a crouching walk
// keeps the steps of the walk.
struct CrouchPoseComponent {
    bool Enabled = true;
    // How far the hips sink, and how far they move back to keep the balance.
    f32 HipsDropM = 0.24f;
    f32 HipsBackM = 0.08f;
    core::Degrees SpineBendDeg{32.0f};
    // Share of the spine bend the neck takes back, so the character looks ahead.
    f32 HeadUpFraction = 0.75f;
    // The arms turn back by this many times the spine bend: they hang a little ahead of the bent back.
    f32 ArmHangRatio = 1.3f;
    // Half of the way down (or up) is done after this many seconds.
    f32 HalfLifeSec = 0.07f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// One foot's lock state, carried between ticks.
struct FootLockFootState {
    bool Locked = false;
    // How long the foot has been pinned this time.
    f32 LockedSec = 0.0f;
    // Motion matching jump count last seen while pinned, how much longer the last such jump holds the foot, and how far
    // the clip's foot may be from the pin meanwhile.
    u32 LockPoseJumpCount = 0;
    f32 JumpHoldSec = 0.0f;
    f32 JumpHoldReachM = 0.0f;
    bool HasPrevious = false;
    core::WorldPosition64 LockWorld{0.0, 0.0, 0.0};
    // World height of the ground the pinned foot stands on: it stays there while the capsule steps up or down a stair
    // and the ground probes move on.
    f64 LockFloorWorldY = 0.0;
    // Height of the support point above its ground when the foot was pinned.
    f32 LockHeightM = 0.0f;
    // Speed the pin still drifts at after catching a foot that was moving (body standing), fading out.
    core::Vec3 PinVelocityMps{0.0f, 0.0f, 0.0f};
    // Where the support point was shown on the last tick, and how fast it moved on the ground plane.
    core::WorldPosition64 PreviousShownWorld{0.0, 0.0, 0.0};
    core::Vec3 ShownVelocityMps{0.0f, 0.0f, 0.0f};
    core::WorldPosition64 PreviousAnimatedWorld{0.0, 0.0, 0.0};
    f32 PreviousHeightM = 0.0f;
    // World offset from the clip's foot to the shown foot, fading out after a release.
    core::Vec3 ReleaseOffsetM{0.0f, 0.0f, 0.0f};
    core::Vec3 ReleaseVelocityMps{0.0f, 0.0f, 0.0f};
    // Height added to a low foot that moves fast, with its spring velocity.
    f32 LiftM = 0.0f;
    f32 LiftVelocityMps = 0.0f;
    // Stepping back to the standing pose after a stop (from the pin in LockWorld to the clip's foot): its length, its
    // height and how far it has come (0 to 1).
    bool Settling = false;
    f32 SettleDurationSec = 0.0f;
    f32 SettleHeightM = 0.0f;
    f32 SettleProgress = 0.0f;
    // How far a foot pinned while the body stands is turned flat on its ball (0 = the clip's pitch, 1 = flat).
    f32 FlattenWeight = 0.0f;
};

// Carried state of the adjustments above (AnimatorRuntimeComponent::Locomotion).
struct LocomotionAdjustmentState {
    FootLockFootState LeftFoot;
    FootLockFootState RightFoot;
    bool HasPreviousEntity = false;
    core::WorldPosition64 PreviousEntityWorld{0.0, 0.0, 0.0};
    bool HasPreviousVelocity = false;
    core::Vec3 PreviousVelocityMps{0.0f, 0.0f, 0.0f};
    // Lean about the character's forward axis (x, positive = toward its right) and right axis (y, positive =
    // forward), radians, and their spring velocities.
    core::Vec2 LeanRad{0.0f, 0.0f};
    core::Vec2 LeanVelocityPerSec{0.0f, 0.0f};
    // Velocity on the ground averaged over the steps of a staircase: its steepness drives the uphill lean.
    core::Vec3 ClimbVelocityMps{0.0f, 0.0f, 0.0f};
    f32 StrideRatio = 1.0f;
    // How long the character has been standing still on the ground.
    f32 StandingSec = 0.0f;
    // Landing absorption: speed of the fall still in progress, and the hips drop (negative) with its spring velocity.
    bool Airborne = false;
    f32 FallSpeedMps = 0.0f;
    f32 LandingDropM = 0.0f;
    f32 LandingDropVelocityMps = 0.0f;
    // Ground height the feet [left, right] follow, in character space.
    bool HasFootGround = false;
    std::array<f32, 2> FootGroundM{0.0f, 0.0f};
    // The probed ground of the last tick, and the spring velocity of the shown ground's offset from it.
    std::array<f32, 2> FootProbeM{0.0f, 0.0f};
    std::array<f32, 2> FootGroundVelocityMps{0.0f, 0.0f};
    // Height added to the hips to follow that ground, with its spring velocity.
    f32 PelvisOffsetM = 0.0f;
    f32 PelvisOffsetVelocityMps = 0.0f;
    // How low the last steps needed the hips: they sink at once and rise slowly.
    f32 PelvisReachM = 0.0f;
    // 0 standing to 1 crouched, with its spring velocity.
    f32 Crouch = 0.0f;
    f32 CrouchVelocityPerSec = 0.0f;
    // How far the hips sink so the legs reach feet pinned while the body stands, with its spring velocity.
    f32 PinnedHipsDropM = 0.0f;
    f32 PinnedHipsDropVelocityMps = 0.0f;
};

// What anim.pose tells the adjustments about the pose it sampled this tick (AnimatorRuntimeComponent::PoseOutput):
// the adjustments read this, never which pose source (blend space, motion matching, turn-around) played.
struct LocomotionPoseOutput {
    // Planar speed the sampled clip's steps travel at (0 = the clip's own steps: no stride warping), and where they go,
    // character-local [x left, z forward] (0 = along the character's travel).
    f32 ClipSpeedMps = 0.0f;
    core::Vec2 ClipDirection{0.0f, 0.0f};
    // The clip itself says which feet [left, right] stand (its own travel differs from the character's, as in a
    // turn-around).
    bool UsesClipContacts = false;
    std::array<bool, 2> ClipContacts{false, false};
    // How many times the source has jumped to another frame so far (motion matching): a foot that landed before a jump
    // keeps a minimum stance.
    u32 PoseJumpCount = 0;
    // The clips are captured turns whose whole body already leans into them (motion matching): lean bends the spine
    // only.
    bool CapturedTurnLean = false;
};

// Joint indices the adjustments touch (-1 = missing; the feature then skips that part).
struct LocomotionJointIndices {
    i32 Hips = -1;
    i32 Spine = -1;
    i32 Chest = -1;
    i32 Neck = -1;
    i32 LeftUpperArm = -1;
    i32 RightUpperArm = -1;
    i32 LeftThigh = -1;
    i32 LeftCalf = -1;
    i32 LeftFoot = -1;
    i32 LeftToes = -1;
    i32 RightThigh = -1;
    i32 RightCalf = -1;
    i32 RightFoot = -1;
    i32 RightToes = -1;
};

// Where the character is this tick (entity transform) and how far the clock moved.
struct LocomotionFrameInfo {
    core::WorldPosition64 EntityWorldPosition{0.0, 0.0, 0.0};
    core::Quat EntityWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 EntityWorldScale{1.0f, 1.0f, 1.0f};
    f32 DeltaSec = 0.0f;
    // False while airborne, ragdolled or in a custom state: foot locks release.
    bool Grounded = true;
    // The character's mover crouches.
    bool Crouching = false;
    // Feet [left, right] the clip itself stands on, when its own travel differs from the character's (a turn-around):
    // replaces the world speed test, and a planted foot may stay farther behind its clip pose.
    bool UsesClipContacts = false;
    std::array<bool, 2> ClipContacts{false, false};
    // Height of the ground under each foot [left, right] in character space (0 = level with the character origin): a
    // stair tread the foot stands on is above or below the capsule's own foot.
    std::array<f32, 2> FootFloorM{0.0f, 0.0f};
    // How many times motion matching has jumped to another frame so far: a foot that landed before a jump keeps a
    // minimum stance.
    u32 PoseJumpCount = 0;
};

// Measures the entity's world velocity from its position history (call once per evaluated tick, first).
void TrackLocomotionVelocity(
    const LocomotionFrameInfo& Frame,
    LocomotionAdjustmentState& State,
    core::Vec3& OutVelocityMps,
    core::Vec3& OutAccelerationMps2
);

// Rotates Spine / Chest local rotations by the springed lean of this tick's acceleration. Pose only (call before
// model matrices are rebuilt).
void ApplyLocomotionLean(
    const asset::SkeletonAssetData& Skeleton,
    const LocomotionJointIndices& Joints,
    const LocomotionLeanComponent& Settings,
    const LocomotionFrameInfo& Frame,
    const core::Vec3& VelocityMps,
    const core::Vec3& AccelerationMps2,
    LocomotionAdjustmentState& State,
    std::vector<JointLocalTransform>& InOutLocalPoses
);

// Moves toward (or out of) the crouch and poses it. Needs current model matrices; updates them.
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
);

// Sinks the hips after a fall and bends the knees and spine to match. Needs current model matrices; updates them.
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
);

// Scales each foot's offset from the hips by clamp(CharacterSpeed / ClipSpeed), turns it from where the clip's steps go
// (ClipVelocityMps, character-local left and forward) to where the character travels, and solves the legs to the new
// spots. Needs current model matrices; updates them.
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
);

// Detects planted feet, pins them in the world and springs released feet back. Needs current model matrices;
// updates them.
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
);

// Drops foot locks and lean (teleports, ragdoll, scene reload): the next tick starts from the clip.
void ResetLocomotionAdjustment(LocomotionAdjustmentState& State);

}  // namespace plana::anim
