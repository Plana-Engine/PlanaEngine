#pragma once

#include <string>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::anim {

enum class AnimPlaybackMode : u8 {
    SingleClip = 0,
    LocomotionBlend = 1,
    AnimGraph = 2,
};

enum class LocomotionAnimState : u8 {
    Grounded = 0,
    Jumping = 1,
    CustomState = 2,
    Ragdoll = 3,
    GetUpFront = 4,
    GetUpBack = 5,
};

struct SkeletalMeshComponent {
    std::string MeshAssetPath;
    std::string SkeletonAssetPath;
    std::string AvatarAssetPath;
    std::string MaterialOverridePath;
    core::Uuid MasterPoseEntityUuid{};
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    bool CastShadows = true;
    bool Visible = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimatorComponent {
    AnimPlaybackMode Mode = AnimPlaybackMode::LocomotionBlend;
    LocomotionAnimState LocomotionState = LocomotionAnimState::Grounded;

    std::string AnimGraphProfile = "default";
    std::string CustomStateName;
    std::string ClipAssetPath;
    std::string IdleClipPath;
    std::string WalkClipPath;
    std::string RunClipPath;
    std::string JumpClipPath;
    std::string OverrideClipPath;

    f32 PlaybackSpeed = 1.0f;
    bool Looping = true;
    f32 CurrentTimeSeconds = 0.0f;
    f32 NormalizedPhase = 0.0f;

    f32 LocomotionSpeedMps = 0.0f;
    // Character-local planar velocity [RightMps (+X), ForwardMps (+Z)] driving 2D BlendSpace.
    core::Vec2 LocalMoveVelocity{0.0f, 0.0f};
    f32 WalkReferenceSpeedMps = 2.4f;
    f32 RunReferenceSpeedMps = 6.0f;
    f32 StateBlendDuration = 0.18f;

    // Upper-body masked / additive action layer name (defined in AnimGraph JSON or direct clip path).
    std::string UpperBodyAction;
    f32 UpperBodyWeight = 0.0f;
    f32 UpperBodyTimeSeconds = 0.0f;

    // Root Motion extraction toggle (auto-enabled on root-motion graph states).
    bool EnableRootMotion = false;

    bool EnableFootIk = false;
    core::Vec3 LeftFootTargetModel{0.0f, 0.0f, 0.0f};
    core::Vec3 RightFootTargetModel{0.0f, 0.0f, 0.0f};
    core::Vec3 LeftFootNormalModel{0.0f, 1.0f, 0.0f};
    core::Vec3 RightFootNormalModel{0.0f, 1.0f, 0.0f};
    f32 PelvisHeightOffsetM = 0.0f;
    f32 FootIkWeight = 0.0f;

    bool Playing = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Practical Humanoid IK configuration & runtime targets (Foot Placement, Look-At, Hand IK).
struct HumanoidIkComponent {
    bool EnableFootPlacement = true;
    f32 FootRayUpMarginM = 0.48f;
    f32 FootRayDownMarginM = 0.55f;
    f32 FootSoleHeightM = 0.045f;
    f32 MaxPelvisDropM = 0.38f;
    f32 MaxPelvisRaiseM = 0.25f;
    f32 PelvisInterpSpeed = 14.0f;
    f32 KneeSwivelAngleDeg = 4.0f;
    f32 FootIkMaxSpeedMps = 7.5f;
    f32 FootIkStrideStartSpeedMps = 0.15f;
    f32 FootIkStrideSpeedRangeMps = 3.0f;
    f32 FootIkStrideWeightDrop = 0.35f;
    f32 FootIkBlendOutSpeed = 10.0f;

    bool EnableLookAt = false;
    core::WorldPos64 LookAtTargetWorld{0.0, 1.6, 5.0};
    f32 LookAtWeight = 0.0f;
    f32 LookAtMaxYawDeg = 75.0f;
    f32 LookAtMaxPitchDeg = 50.0f;

    bool EnableHandIk = true;
    core::Vec3 LeftHandTargetModel{0.18f, 1.02f, 0.42f};
    core::Vec3 RightHandTargetModel{-0.18f, 1.02f, 0.42f};
    core::Vec3 LeftHandPoleModel{0.45f, -0.80f, -0.38f};
    core::Vec3 RightHandPoleModel{-0.45f, -0.80f, -0.38f};
    f32 HandIkWeight = 0.0f;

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
    f32 BlinkTimerSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Zero-Copy MasterPose modular character outfit slots sharing the entity's evaluated bone palette.
struct ModularCharacterComponent {
    bool Enabled = true;
    std::string HeadMeshPath;
    std::string HairMeshPath;
    std::string TopMeshPath;
    std::string BottomMeshPath;
    std::string ShoesMeshPath;
    std::string AccessoryMeshPath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Opt-in VRM SpringBone secondary physics (hair / cloth / accessories) for a SkeletalMesh entity whose
// cooked avatar carries "spring_bones" data. Scales multiply the global "springbone" tuning domain.
struct SpringBoneComponent {
    bool Enabled = true;
    f32 WindScale = 1.0f;
    f32 StiffnessScale = 1.0f;
    f32 GravityScale = 1.0f;
    f32 DragScale = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Attaches an entity's world Transform to a named Bone Socket on a target humanoid entity.
struct SocketAttachmentComponent {
    bool Enabled = true;
    core::Uuid TargetEntityUuid{};
    std::string TargetEntityName;
    std::string SocketName;
    core::Vec3 LocalOffset{0.0f, 0.0f, 0.0f};
    core::Quat LocalRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 LocalScale{1.0f, 1.0f, 1.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::anim
