#pragma once

#include <string>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/GroundMotion.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"

namespace plana::character {
struct CharacterWriteKey;
}  // namespace plana::character

namespace plana::anim {

enum class LocomotionAnimationState : u8 {
    Grounded = 0,
    Jumping = 1,
    CustomState = 2,
    Ragdoll = 3,
    GetUpFront = 4,
    GetUpBack = 5,
};

struct SkinnedMeshComponent {
    core::SkeletonPath SkeletonAssetPath;
    core::AvatarPath AvatarAssetPath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LeaderPoseComponent {
    world::EntityRef Leader{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimatorComponent {
    f32 PlaybackSpeed = 1.0f;
    f32 StartTimeSec = 0.0f;

    f32 TransitionHalfLifeSec = 0.05f;

    core::StringId UpperBodyAction;
    f32 UpperBodyWeight = 0.0f;

    bool EnableRootMotion = false;

    bool Playing = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationClipPlayerComponent {
    core::AnimationClipPath ClipAssetPath;
    bool Looping = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationGraphPlayerComponent {
    core::AnimationGraphPath Graph;
    core::StringId CustomStateName;
    core::AnimationClipPath OverrideClipPath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationActionRequest {
    world::EntityRef Target{};
    core::StringId StateName;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationUpperBodyActionRequest {
    world::EntityRef Target{};
    core::StringId ActionName;
    f32 Weight = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationExternalDriveRequest {
    world::EntityRef Target{};
    core::AnimationClipPath ClipPath;
    f32 TimeSec = 0.0f;
    bool Cut = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationRagdollPoseRequest {
    world::EntityRef Target{};
    std::vector<RagdollLimbWorldPose> Limbs;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FootPlacementComponent {
    bool Enabled = true;
    f32 RayUpMarginM = 0.48f;
    f32 RayDownMarginM = 0.55f;
    f32 SoleHeightM = 0.045f;
    f32 MaxPelvisDropM = 0.38f;
    f32 MaxPelvisRaiseM = 0.25f;
    f32 PelvisInterpSpeed = 14.0f;
    core::Degrees KneeSwivelAngleDeg{4.0f};
    f32 MaxSpeedMps = 7.5f;
    f32 BlendOutSpeed = 10.0f;

    f32 GroundHalfLifeSec = 0.04f;
    f32 SlopeHalfLifeSec = 0.01f;
    f32 MaxSlopeProbeSpeedMps = 3.6f;
    f32 StraightLegRatio = 0.975f;
    f32 PelvisDropMarginM = 0.17f;
    f32 PelvisHalfLifeSec = 0.06f;
    f32 PelvisRiseHalfLifeSec = 0.12f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FootPlacementRuntimeComponent {
    using WriteKey = character::CharacterWriteKey;
    using RuntimeOf = FootPlacementComponent;

    bool Active = false;
    f32 Weight = 0.0f;
    f32 PelvisHeightOffsetM = 0.0f;
    core::Vec3 LeftFootTargetModel{0.0f, 0.0f, 0.0f};
    core::Vec3 RightFootTargetModel{0.0f, 0.0f, 0.0f};
    core::Vec3 LeftFootNormalModel{0.0f, 1.0f, 0.0f};
    core::Vec3 RightFootNormalModel{0.0f, 1.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LocomotionInputRuntimeComponent {
    using WriteKey = character::CharacterWriteKey;
    using RuntimeOf = AnimatorComponent;

    LocomotionAnimationState Posture = LocomotionAnimationState::Grounded;
    bool OnGround = true;
    f32 LocomotionSpeedMps = 0.0f;
    core::Vec2 LocalMoveVelocityMps{0.0f, 0.0f};
    core::Vec2 LocalMoveInput{0.0f, 0.0f};
    core::GroundMoveLimits LocalMoveLimits{};
    bool Crouching = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LookAtIkComponent {
    bool Enabled = true;
    core::WorldPosition64 TargetWorld{0.0, 1.6, -5.0};
    f32 Weight = 0.0f;
    core::Degrees MaxYawDeg{75.0f};
    core::Degrees MaxPitchDeg{50.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct HandIkComponent {
    bool Enabled = true;
    core::Vec3 LeftTargetModel{-0.18f, 1.02f, -0.42f};
    core::Vec3 RightTargetModel{0.18f, 1.02f, -0.42f};
    core::Vec3 LeftPoleModel{-0.45f, -0.80f, 0.38f};
    core::Vec3 RightPoleModel{0.45f, -0.80f, 0.38f};
    f32 Weight = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Facial Expression & Morph Target preset weights (VRM 1.0 / ARKit compatible + deterministic
// blink).
struct ExpressionComponent {
    f32 Happy = 0.0f;
    f32 Angry = 0.0f;
    f32 Sad = 0.0f;
    f32 Relaxed = 0.0f;
    f32 Surprised = 0.0f;
    f32 Blink = 0.0f;
    f32 Aa = 0.0f;
    f32 Ih = 0.0f;
    f32 Ou = 0.0f;
    f32 Ee = 0.0f;
    f32 Oh = 0.0f;

    bool AutoBlinkEnabled = true;
    f32 BlinkIntervalSec = 3.8f;
    f32 BlinkDurationSec = 0.14f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Optional VRM SpringBone secondary physics (hair / cloth / accessories) for a SkinnedMesh entity whose
// cooked avatar carries "spring_bones" data. Scales multiply the global "spring_bone" tuning domain.
struct SpringBoneComponent {
    bool Enabled = true;
    f32 WindScale = 1.0f;
    f32 StiffnessScale = 1.0f;
    f32 GravityScale = 1.0f;
    f32 DragScale = 1.0f;
    f32 AnchorInertiaScale = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::anim
