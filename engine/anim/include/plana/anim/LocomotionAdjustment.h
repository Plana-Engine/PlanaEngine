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

struct FootLockComponent {
    bool Enabled = true;
    f32 BallContactHeightM = 0.05f;
    f32 ContactHeightM = 0.13f;
    f32 ContactSpeedMps = 0.9f;
    f32 UnlockDistanceM = 0.16f;
    f32 ReleaseHalfLifeSec = 0.06f;
    f32 SwingClearanceM = 0.06f;
    f32 SettleStepDistanceM = 0.05f;

    f32 LockedSpeedRatio = 1.5f;
    f32 ClipContactReachRatio = 2.5f;

    f32 FullSwingSpeedRatio = 3.0f;
    f32 LiftHalfLifeSec = 0.025f;
    f32 OutOfFloorHalfLifeSec = 0.008f;
    f32 LiftLookaheadSec = 0.05f;

    f32 StandingSpeedMps = 0.1f;
    f32 SettleDelaySec = 0.1f;
    f32 SettleBaseSec = 0.24f;
    f32 SettleSecPerM = 0.6f;
    f32 SettleLiftFraction = 0.35f;
    f32 SettleTravelStartFraction = 0.25f;

    f32 FlattenHalfLifeSec = 0.06f;
    f32 PinnedReachRatio = 0.985f;
    f32 PinnedHipsHalfLifeSec = 0.05f;
    f32 PinStopHalfLifeSec = 0.025f;

    f32 MinStanceSec = 0.1f;
    f32 JumpHoldSec = 0.1f;
    f32 JumpHoldReachM = 0.08f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LocomotionLeanComponent {
    bool Enabled = true;
    f32 LeanDegPerMps2 = 1.6f;
    core::Degrees MaxLeanDeg{9.0f};
    f32 LeanHalfLifeSec = 0.12f;
    f32 UphillFraction = 0.35f;
    f32 UphillHalfLifeSec = 0.15f;
    core::Degrees MaxUphillDeg{40.0f};
    f32 UphillFullSpeedMps = 1.0f;
    f32 SpineFraction = 0.6f;
    f32 BodyFraction = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct StrideWarpingComponent {
    bool Enabled = true;
    f32 MinStrideRatio = 0.7f;
    f32 MaxStrideRatio = 1.5f;
    f32 MinSpeedMps = 0.3f;
    f32 HalfLifeSec = 0.06f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LandingAbsorptionComponent {
    bool Enabled = true;
    f32 FallSpeedFraction = 1.0f;
    f32 RunningSpeedMps = 4.0f;
    f32 RunningScale = 0.5f;
    f32 HardLandingSpeedMps = 9.0f;
    f32 MaxDropM = 0.32f;
    f32 RecoverHalfLifeSec = 0.13f;
    core::Degrees SpineBendDegPerM{70.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CrouchPoseComponent {
    bool Enabled = true;
    f32 HipsDropM = 0.24f;
    f32 HipsBackM = 0.08f;
    core::Degrees SpineBendDeg{32.0f};
    f32 HeadUpFraction = 0.75f;
    f32 ArmHangRatio = 1.3f;
    f32 HalfLifeSec = 0.07f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FootLockFootState {
    bool Locked = false;
    f32 LockedSec = 0.0f;
    u32 LockPoseJumpCount = 0;
    f32 JumpHoldSec = 0.0f;
    f32 JumpHoldReachM = 0.0f;
    bool HasPrevious = false;
    core::WorldPosition64 LockWorld{0.0, 0.0, 0.0};
    f64 LockFloorWorldY = 0.0;
    f32 LockHeightM = 0.0f;
    core::Vec3 PinVelocityMps{0.0f, 0.0f, 0.0f};
    core::WorldPosition64 PreviousShownWorld{0.0, 0.0, 0.0};
    core::Vec3 ShownVelocityMps{0.0f, 0.0f, 0.0f};
    core::WorldPosition64 PreviousAnimatedWorld{0.0, 0.0, 0.0};
    f32 PreviousHeightM = 0.0f;
    core::Vec3 ReleaseOffsetM{0.0f, 0.0f, 0.0f};
    core::Vec3 ReleaseVelocityMps{0.0f, 0.0f, 0.0f};
    f32 LiftM = 0.0f;
    f32 LiftVelocityMps = 0.0f;
    bool Settling = false;
    f32 SettleDurationSec = 0.0f;
    f32 SettleHeightM = 0.0f;
    f32 SettleProgress = 0.0f;
    f32 FlattenWeight = 0.0f;
};

struct LocomotionAdjustmentState {
    FootLockFootState LeftFoot;
    FootLockFootState RightFoot;
    bool HasPreviousEntity = false;
    core::WorldPosition64 PreviousEntityWorld{0.0, 0.0, 0.0};
    bool HasPreviousVelocity = false;
    core::Vec3 PreviousVelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec2 LeanRad{0.0f, 0.0f};
    core::Vec2 LeanVelocityPerSec{0.0f, 0.0f};
    core::Vec3 ClimbVelocityMps{0.0f, 0.0f, 0.0f};
    f32 StrideRatio = 1.0f;
    f32 StandingSec = 0.0f;
    bool Airborne = false;
    f32 FallSpeedMps = 0.0f;
    f32 LandingDropM = 0.0f;
    f32 LandingDropVelocityMps = 0.0f;
    bool HasFootGround = false;
    std::array<f32, 2> FootGroundM{0.0f, 0.0f};
    std::array<f32, 2> FootProbeM{0.0f, 0.0f};
    std::array<f32, 2> FootGroundVelocityMps{0.0f, 0.0f};
    f32 PelvisOffsetM = 0.0f;
    f32 PelvisOffsetVelocityMps = 0.0f;
    f32 PelvisReachM = 0.0f;
    f32 Crouch = 0.0f;
    f32 CrouchVelocityPerSec = 0.0f;
    f32 PinnedHipsDropM = 0.0f;
    f32 PinnedHipsDropVelocityMps = 0.0f;
};

struct LocomotionPoseOutput {
    f32 ClipSpeedMps = 0.0f;
    core::Vec2 ClipDirection{0.0f, 0.0f};
    bool UsesClipContacts = false;
    std::array<bool, 2> ClipContacts{false, false};
    u32 PoseJumpCount = 0;
    bool CapturedTurnLean = false;
};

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

struct LocomotionFrameInfo {
    // Less the way the ground carried the entity (EvaluationWorkItem::PositionOnGround), as is every world position
    // kept in LocomotionAdjustmentState: a foot pinned to a lift rides it, and standing on it is no motion.
    core::WorldPosition64 EntityWorldPosition{0.0, 0.0, 0.0};
    core::Quat EntityWorldRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 EntityWorldScale{1.0f, 1.0f, 1.0f};
    f32 DeltaSec = 0.0f;
    bool Grounded = true;
    bool Crouching = false;
    bool UsesClipContacts = false;
    std::array<bool, 2> ClipContacts{false, false};
    std::array<f32, 2> FootFloorM{0.0f, 0.0f};
    u32 PoseJumpCount = 0;
};

void TrackLocomotionVelocity(
    const LocomotionFrameInfo& Frame,
    LocomotionAdjustmentState& State,
    core::Vec3& OutVelocityMps,
    core::Vec3& OutAccelerationMps2
);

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

void ApplyCrouchPose(
    const asset::SkeletonAssetData& Skeleton,
    const LocomotionJointIndices& Joints,
    const CrouchPoseComponent& Settings,
    const LocomotionFrameInfo& Frame,
    LocomotionAdjustmentState& State,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices
);

void ApplyLandingAbsorption(
    const asset::SkeletonAssetData& Skeleton,
    const LocomotionJointIndices& Joints,
    const LandingAbsorptionComponent& Settings,
    const LocomotionFrameInfo& Frame,
    const core::Vec3& VelocityMps,
    LocomotionAdjustmentState& State,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices
);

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
    std::vector<core::Mat4>& InOutSkinningMatrices
);

void ApplyFootLock(
    const asset::SkeletonAssetData& Skeleton,
    const LocomotionJointIndices& Joints,
    const FootLockComponent& Settings,
    const LocomotionFrameInfo& Frame,
    LocomotionAdjustmentState& State,
    std::vector<JointLocalTransform>& InOutLocalPoses,
    std::vector<core::Mat4>& InOutModelMatrices,
    std::vector<core::Mat4>& InOutSkinningMatrices
);

void ResetLocomotionAdjustment(LocomotionAdjustmentState& State);

}  // namespace plana::anim
