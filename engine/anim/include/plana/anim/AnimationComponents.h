#pragma once

#include <string>

#include "plana/core/Angle.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/EntityRef.h"

namespace plana::anim {

enum class AnimationPlaybackMode : u8 {
    SingleClip = 0,
    LocomotionBlend = 1,
    AnimationGraph = 2,
};

// How a change of LocomotionState blends: Inertialization plays the new state at once and fades out the offset to
// the old pose (Inertialization.h); Crossfade blends from a frozen snapshot of the old pose over StateBlendDuration.
enum class AnimationTransitionMode : u8 {
    Inertialization = 0,
    Crossfade = 1,
};

enum class LocomotionAnimationState : u8 {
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
    // Modular characters: each outfit part is its own SkeletalMesh entity whose MasterPose links the body
    // entity; the part reuses the master's evaluated bone palette (zero copy) instead of animating itself.
    world::EntityRef MasterPose{};
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    bool CastShadows = true;
    bool Visible = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimatorComponent {
    AnimationPlaybackMode Mode = AnimationPlaybackMode::LocomotionBlend;
    LocomotionAnimationState LocomotionState = LocomotionAnimationState::Grounded;

    std::string AnimationGraphProfile = "default";
    std::string CustomStateName;
    std::string ClipAssetPath;
    std::string IdleClipPath;
    std::string WalkClipPath;
    std::string RunClipPath;
    std::string JumpClipPath;
    std::string OverrideClipPath;

    f32 PlaybackSpeed = 1.0f;
    bool Looping = true;
    f32 CurrentTimeSec = 0.0f;
    f32 NormalizedPhase = 0.0f;

    f32 LocomotionSpeedMps = 0.0f;
    // Character-local planar velocity [LeftMps (+X), ForwardMps (+Z)] driving 2D BlendSpace (right is -X).
    core::Vec2 LocalMoveVelocity{0.0f, 0.0f};
    // Direction the character is asked to go, same frame, length 0 (no input) to 1. Telemetry (not saved).
    core::Vec2 LocalMoveIntent{0.0f, 0.0f};
    f32 WalkReferenceSpeedMps = 2.4f;
    f32 RunReferenceSpeedMps = 6.0f;
    f32 StateBlendDuration = 0.18f;
    AnimationTransitionMode TransitionMode = AnimationTransitionMode::Inertialization;
    // Inertialization: the offset to the old pose halves every this many seconds (about 4 half-lives to vanish).
    f32 TransitionHalfLifeSec = 0.05f;

    // Upper-body masked / additive action layer name (defined in AnimationGraph JSON or direct clip path).
    std::string UpperBodyAction;
    f32 UpperBodyWeight = 0.0f;
    f32 UpperBodyTimeSec = 0.0f;

    // Root Motion extraction toggle (auto-enabled on root-motion graph states).
    bool EnableRootMotion = false;

    bool Playing = true;

    // Drive by an external clock (`runtime.timeline`): set every tick before anim.step, which consumes it. While
    // set, anim.step plays ExternalClipPath at ExternalTimeSec (SingleClip, not looping, not advanced) and
    // suspends auto blink, leaving every authored field above untouched; a driver that stops setting it hands the
    // entity back to them on the next tick. Telemetry (not saved).
    bool ExternalDriveActive = false;
    // Whether the last advancing anim.step played the drive. Zero-dt refreshes (frames without a tick, offscreen
    // captures) keep evaluating the drive while this is set, so the pose never drops to the authored clip between
    // ticks. Telemetry (not saved).
    bool ExternalDriveApplied = false;
    std::string ExternalClipPath;
    f32 ExternalTimeSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Humanoid IK features. Each is its own component: attach it to turn the feature on (Enabled pauses it without
// losing its settings). The solvers run inside anim.step after the base pose; see docs/ARCHITECTURE.md.

// Physics-raycast foot placement with pelvis height compensation. runtime.humanoid_post_physics probes the ground
// and writes the telemetry block every tick; anim.step reads it. Telemetry fields are Inspectable only (not saved).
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
    f32 StrideStartSpeedMps = 0.15f;
    f32 StrideSpeedRangeMps = 3.0f;
    f32 StrideWeightDrop = 0.35f;
    f32 BlendOutSpeed = 10.0f;

    // Telemetry: solved targets in character model space, carried to the next tick for smoothing.
    bool Active = false;
    f32 Weight = 0.0f;
    f32 PelvisHeightOffsetM = 0.0f;
    core::Vec3 LeftFootTargetModel{0.0f, 0.0f, 0.0f};
    core::Vec3 RightFootTargetModel{0.0f, 0.0f, 0.0f};
    core::Vec3 LeftFootNormalModel{0.0f, 1.0f, 0.0f};
    core::Vec3 RightFootNormalModel{0.0f, 1.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Head / neck / chest look-at toward a world point, clamped to a yaw / pitch cone.
struct LookAtIkComponent {
    bool Enabled = true;
    core::WorldPosition64 TargetWorld{0.0, 1.6, 5.0};
    f32 Weight = 0.0f;
    core::Degrees MaxYawDeg{75.0f};
    core::Degrees MaxPitchDeg{50.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Two-bone left / right hand IK toward model-space targets (e.g. a steering wheel set by gameplay).
struct HandIkComponent {
    bool Enabled = true;
    core::Vec3 LeftTargetModel{0.18f, 1.02f, 0.42f};
    core::Vec3 RightTargetModel{-0.18f, 1.02f, 0.42f};
    core::Vec3 LeftPoleModel{0.45f, -0.80f, -0.38f};
    core::Vec3 RightPoleModel{-0.45f, -0.80f, -0.38f};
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
    f32 BlinkTimerSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Optional VRM SpringBone secondary physics (hair / cloth / accessories) for a SkeletalMesh entity whose
// cooked avatar carries "spring_bones" data. Scales multiply the global "springbone" tuning domain.
struct SpringBoneComponent {
    bool Enabled = true;
    f32 WindScale = 1.0f;
    f32 StiffnessScale = 1.0f;
    f32 GravityScale = 1.0f;
    f32 DragScale = 1.0f;
    f32 AnchorInertiaScale = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Attaches an entity's world Transform to a named Bone Socket on a target humanoid entity.
struct SocketAttachmentComponent {
    bool Enabled = true;
    // The humanoid entity whose bone socket this entity follows (saved as its Uuid).
    world::EntityRef Target{};
    std::string SocketName;
    core::Vec3 LocalOffset{0.0f, 0.0f, 0.0f};
    core::Quat LocalRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 LocalScale{1.0f, 1.0f, 1.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::anim
