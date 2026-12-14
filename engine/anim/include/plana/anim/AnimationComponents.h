#pragma once

#include <string>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/GroundMotion.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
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

// Skinning for the entity's world::MeshComponent, whose asset is a skinned model: the skeleton that poses it and the
// humanoid avatar (bone names, sockets) of that skeleton. Everything that animates or adjusts a pose (Animator, its
// players, IK, SpringBone, Expression) requires it. The pose it shows is in SkinnedMeshRuntimeComponent.
struct SkinnedMeshComponent {
    core::SkeletonPath SkeletonAssetPath;
    core::AvatarPath AvatarAssetPath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Modular characters: an outfit part is its own SkinnedMesh entity that shows the pose of Leader (the body entity),
// reusing its evaluated bone palette (zero copy) instead of animating itself. The skeletons must match.
struct LeaderPoseComponent {
    world::EntityRef Leader{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// How the scene and game code ask the animation to play, whichever player plays it (AnimationClipPlayerComponent or
// AnimationGraphPlayerComponent below). Playback state the engine writes (clip times, phase, the character's movement,
// the timeline drive) lives in AnimatorRuntimeComponent instead.
struct AnimatorComponent {
    f32 PlaybackSpeed = 1.0f;
    // Clip time the entity starts at (AnimatorRuntimeComponent::CurrentTimeSec when its animation state is created),
    // e.g. to keep two characters playing the same clip out of step.
    f32 StartTimeSec = 0.0f;

    // A state change plays the new state at once and fades out the offset to the old pose
    // (Inertialization.h): the offset halves every this many seconds (about 4 half-lives to vanish; 0 = cut).
    f32 TransitionHalfLifeSec = 0.05f;

    // Upper-body masked / additive layer kept on (aiming, carrying): a clip path, or a layer name of the graph profile
    // of an AnimationGraphPlayer. A one-shot layer (a wave, a hit recoil) is an AnimationUpperBodyActionRequest
    // instead.
    std::string UpperBodyAction;
    f32 UpperBodyWeight = 0.0f;

    // Root Motion extraction toggle (auto-enabled on root-motion graph states).
    bool EnableRootMotion = false;

    bool Playing = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// What the Animator plays, one of two (an entity holds at most one; with neither it holds the bind pose):
// AnimationClipPlayer plays one clip (posed characters, timelines) on the Animator's clock.
struct AnimationClipPlayerComponent {
    core::AnimationClipPath ClipAssetPath;
    bool Looping = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// AnimationGraphPlayer plays an animation graph file (anim::AnimationGraph): the locomotion blend space or motion
// matching while Grounded, a state clip otherwise. Without a graph it holds the bind pose.
struct AnimationGraphPlayerComponent {
    core::AnimationGraphPath Graph;
    // Graph state the entity stays in while it stands on the ground (sitting, an emote loop); empty = the locomotion
    // blend space. Jumping, ragdoll and getting up play over it, and an AnimationActionRequest plays once over it. A
    // state kept here should loop: its on_finish is not followed.
    std::string CustomStateName;
    // Played for CustomStateName when the graph has no state of that name.
    core::AnimationClipPath OverrideClipPath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Plays the graph state StateName on Entity once (a roll, a hit reaction, an emote), over the Animator's
// CustomStateName, then follows the state's on_finish, or goes back when it has none. Leaving the ground (jumping,
// ragdoll) ends it. Sending the state that is playing starts it again.
struct AnimationActionRequest {
    world::EntityRef Target{};
    std::string StateName;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Plays the upper-body layer ActionName (graph layer name or clip path) once at Weight over the Animator's
// UpperBodyAction. Sending the layer that is playing starts it again.
struct AnimationUpperBodyActionRequest {
    world::EntityRef Target{};
    std::string ActionName;
    f32 Weight = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Plays ClipPath at TimeSec on Entity for this tick instead of its Animator's player (as a clip player, not looping,
// not advanced), leaving the Animator untouched; auto blink pauses meanwhile. An external clock (`runtime.timeline`)
// sends one every tick before anim.prepare, which takes them; when they stop, the entity goes back to its Animator on
// the next tick.
struct AnimationExternalDriveRequest {
    world::EntityRef Target{};
    core::AnimationClipPath ClipPath;
    f32 TimeSec = 0.0f;
    // The time jumped (a seek): SpringBone motion restarts instead of swinging from the old pose.
    bool Cut = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Where Target's active ragdoll put its limbs after this tick's physics step, sent by character.humanoid_post_physics:
// the skeleton takes these world poses instead of an animated pose. Taken by anim.ragdoll_pose right after.
struct AnimationRagdollPoseRequest {
    world::EntityRef Target{};
    // Limb world poses with the skeleton joint each one drives (C++ only; not reflected).
    std::vector<RagdollLimbWorldPose> Limbs;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Humanoid IK features. Each is its own component: attach it to turn the feature on (Enabled pauses it without
// losing its settings). The solvers run in anim.adjust after the base pose; see docs/ARCHITECTURE.md.

// Physics-raycast foot placement with pelvis height compensation. character.humanoid_post_physics probes the ground
// and writes the telemetry block every tick; anim.adjust reads it. Telemetry fields are Transient | ReadOnly (not
// saved).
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

    // Ground that rises or falls smoothly (a slope) is followed almost at once; where the probe steps (a stair edge)
    // the shown ground eases to the new height. The probe counts as a slope while it moves no faster than
    // MaxSlopeProbeSpeedMps.
    f32 GroundHalfLifeSec = 0.04f;
    f32 SlopeHalfLifeSec = 0.01f;
    f32 MaxSlopeProbeSpeedMps = 3.6f;
    // The hips sink until a leg that reaches its ground uses at most this share of its length, at most
    // PelvisDropMarginM past MaxPelvisDropM; they follow with PelvisHalfLifeSec, and rise back more slowly between the
    // steps down a slope (the knee of the standing leg stays a little bent).
    f32 StraightLegRatio = 0.975f;
    f32 PelvisDropMarginM = 0.17f;
    f32 PelvisHalfLifeSec = 0.06f;
    f32 PelvisRiseHalfLifeSec = 0.12f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The ground the character foot probe found for a FootPlacementComponent entity, in character model space, carried to
// the next tick for smoothing (runtime only, never saved). The probe needs physics raycasts, so engine/character adds
// it and is its only writer (AGENTS.md rule `write-owner`); anim reads it.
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

// How the character's physics leaves it this tick, for its animation: the posture (ragdoll, getting up, airborne),
// whether its feet stand on the ground, and its movement in the entity's local frame. character.humanoid_post_physics
// decides them once from the CharacterController and Ragdoll and is the only writer (AGENTS.md rule `write-owner`);
// the next tick's anim.prepare and the foot probe read them. The values hold until the next write: an entity nothing
// moves stands Grounded, still, on its feet.
struct LocomotionInputRuntimeComponent {
    using WriteKey = character::CharacterWriteKey;
    using RuntimeOf = AnimatorComponent;

    // Grounded lets the Animator's CustomStateName and actions decide what plays.
    LocomotionAnimationState Posture = LocomotionAnimationState::Grounded;
    // The feet stand on the ground (foot placement may plant them): not in a ragdoll, not moved by game code, and on
    // the ground or stepping down stairs.
    bool OnGround = true;
    // Planar speed, character-local velocity [x, z] driving the 2D blend space (core::Axis: forward -Z, right +X),
    // the direction it is asked to go (length 0 = no input, up to 1) and the ground rules its mover follows (zero
    // when nothing moves it by them; motion matching steps them forward to predict the path; C++ only).
    f32 LocomotionSpeedMps = 0.0f;
    core::Vec2 LocalMoveVelocityMps{0.0f, 0.0f};
    core::Vec2 LocalMoveInput{0.0f, 0.0f};
    core::GroundMoveLimits LocalMoveLimits{};
    // Its mover crouches (CrouchPoseComponent poses it).
    bool Crouching = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Head / neck / chest look-at toward a world point, clamped to a yaw / pitch cone.
struct LookAtIkComponent {
    bool Enabled = true;
    core::WorldPosition64 TargetWorld{0.0, 1.6, -5.0};
    f32 Weight = 0.0f;
    core::Degrees MaxYawDeg{75.0f};
    core::Degrees MaxPitchDeg{50.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Two-bone left / right hand IK toward model-space targets (e.g. a lever or handle set by gameplay).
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
