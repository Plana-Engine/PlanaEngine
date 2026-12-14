#include "plana/anim/AnimationComponents.h"

#include <array>
#include <span>

#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/anim/SpringBoneRuntimeComponent.h"

namespace plana::anim {

const core::TypeDescriptor& SkinnedMeshComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SkinnedMeshComponent>(
            "SkinnedMesh",
            "Skinning of the entity's Mesh (a skinned model): skeleton and humanoid avatar"
        )
            .Requires<world::MeshComponent>()
            .Field(
                "SkeletonAssetPath",
                &SkinnedMeshComponent::SkeletonAssetPath,
                core::FieldFlags::None,
                "Logical cooked skeleton path"
            )
            .Field(
                "AvatarAssetPath",
                &SkinnedMeshComponent::AvatarAssetPath,
                core::FieldFlags::None,
                "Optional .avatar.json path (auto-resolved from skeleton if empty)"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& LeaderPoseComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LeaderPoseComponent>(
            "LeaderPose",
            "The SkinnedMesh shows the pose of Leader (an outfit part following the body), sharing its bone palette"
        )
            .Requires<SkinnedMeshComponent>()
            .Field(
                "Leader",
                &LeaderPoseComponent::Leader,
                core::FieldFlags::None,
                "Entity (Uuid) whose pose and bone palette this one shows (zero copy; skeletons must match)"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimatorComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimatorComponent>(
            "Animator",
            "Playback speed, clock, state transitions, upper-body layer and root motion of the entity's clip or graph "
            "player"
        )
            .Requires<SkinnedMeshComponent>()
            .MarkRootOnly()
            .Field(
                "PlaybackSpeed",
                &AnimatorComponent::PlaybackSpeed,
                core::FieldFlags::None,
                "Animation playback rate multiplier"
            )
            .Field(
                "StartTimeSec",
                &AnimatorComponent::StartTimeSec,
                core::FieldFlags::None,
                "Clip time the entity starts at (its animation clock begins here)"
            )
            .Field(
                "TransitionHalfLifeSec",
                &AnimatorComponent::TransitionHalfLifeSec,
                core::FieldFlags::None,
                "State change: seconds for the offset to the old pose to halve (0 = cut)"
            )
            .Field(
                "UpperBodyAction",
                &AnimatorComponent::UpperBodyAction,
                core::FieldFlags::None,
                "Upper-body masked/additive layer: a clip path, or a layer of the graph player's profile"
            )
            .Field(
                "UpperBodyWeight",
                &AnimatorComponent::UpperBodyWeight,
                core::FieldFlags::None,
                "Upper-body layer blend weight [0..1]"
            )
            .Field(
                "EnableRootMotion",
                &AnimatorComponent::EnableRootMotion,
                core::FieldFlags::None,
                "Extract horizontal root displacement from clip"
            )
            .Field(
                "Playing",
                &AnimatorComponent::Playing,
                core::FieldFlags::None,
                "Advance animation time on fixed ticks"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationClipPlayerComponent::DescribeType() {
    static const core::TypeDescriptor Description = core::TypeBuilder<AnimationClipPlayerComponent>(
                                                        "AnimationClipPlayer",
                                                        "The Animator plays one clip (posed characters, timelines)"
    )
                                                        .Requires<SkinnedMeshComponent, AnimatorComponent>()
                                                        .Field(
                                                            "ClipAssetPath",
                                                            &AnimationClipPlayerComponent::ClipAssetPath,
                                                            core::FieldFlags::None,
                                                            "Clip the Animator plays"
                                                        )
                                                        .Field(
                                                            "Looping",
                                                            &AnimationClipPlayerComponent::Looping,
                                                            core::FieldFlags::None,
                                                            "Wrap clip playback at duration boundary"
                                                        )
                                                        .Build();
    return Description;
}

const core::TypeDescriptor& AnimationGraphPlayerComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationGraphPlayerComponent>(
            "AnimationGraphPlayer",
            "The Animator plays an animation graph (locomotion blend space or motion matching, states, actions)"
        )
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .ConflictsWith<AnimationClipPlayerComponent>()
            .Field(
                "Graph",
                &AnimationGraphPlayerComponent::Graph,
                core::FieldFlags::None,
                "Animation graph file (*.animgraph.json), e.g. "
                "engine://animation_graphs/humanoid_blend_space.animgraph.json"
            )
            .Field(
                "CustomStateName",
                &AnimationGraphPlayerComponent::CustomStateName,
                core::FieldFlags::None,
                "Graph state kept while grounded (empty = locomotion blend space); actions, jumps and ragdoll play "
                "over it"
            )
            .Field(
                "OverrideClipPath",
                &AnimationGraphPlayerComponent::OverrideClipPath,
                core::FieldFlags::None,
                "Clip played for CustomStateName when the graph has no state of that name"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& FootPlacementComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<FootPlacementComponent>(
            "FootPlacement",
            "Physics-raycast foot placement IK with pelvis height compensation"
        )
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field(
                "Enabled",
                &FootPlacementComponent::Enabled,
                core::FieldFlags::None,
                "Probe the ground and apply foot placement / pelvis compensation"
            )
            .Field(
                "RayUpMarginM",
                &FootPlacementComponent::RayUpMarginM,
                core::FieldFlags::None,
                "Upward raycast start margin above animated ankle (meters)"
            )
            .AtLeast(0.1)
            .Field(
                "RayDownMarginM",
                &FootPlacementComponent::RayDownMarginM,
                core::FieldFlags::None,
                "Downward raycast reach below character root (meters)"
            )
            .AtLeast(0.1)
            .Field(
                "SoleHeightM",
                &FootPlacementComponent::SoleHeightM,
                core::FieldFlags::None,
                "Vertical ankle-to-sole thickness (meters)"
            )
            .AtLeast(0.0)
            .Field(
                "MaxPelvisDropM",
                &FootPlacementComponent::MaxPelvisDropM,
                core::FieldFlags::None,
                "Maximum downward pelvis compensation (meters)"
            )
            .AtLeast(0.0)
            .Field(
                "MaxPelvisRaiseM",
                &FootPlacementComponent::MaxPelvisRaiseM,
                core::FieldFlags::None,
                "Maximum upward pelvis compensation clamp (meters)"
            )
            .AtLeast(0.0)
            .Field(
                "PelvisInterpSpeed",
                &FootPlacementComponent::PelvisInterpSpeed,
                core::FieldFlags::None,
                "Exponential smoothing rate for pelvis height offset"
            )
            .AtLeast(1.0)
            .Field(
                "KneeSwivelAngleDeg",
                &FootPlacementComponent::KneeSwivelAngleDeg,
                core::FieldFlags::None,
                "Outward knee pole-vector swivel bias (degrees)"
            )
            .Field(
                "MaxSpeedMps",
                &FootPlacementComponent::MaxSpeedMps,
                core::FieldFlags::None,
                "Planar speed cutoff above which foot placement blends out (m/s)"
            )
            .AtLeast(0.5)
            .Field(
                "BlendOutSpeed",
                &FootPlacementComponent::BlendOutSpeed,
                core::FieldFlags::None,
                "Blend-out rate when airborne or above max speed (1/s)"
            )
            .AtLeast(0.5)
            .Field(
                "GroundHalfLifeSec",
                &FootPlacementComponent::GroundHalfLifeSec,
                core::FieldFlags::None,
                "A foot eases onto a ground that stepped (a stair edge) with this half-life"
            )
            .AtLeast(0.001)
            .Field(
                "SlopeHalfLifeSec",
                &FootPlacementComponent::SlopeHalfLifeSec,
                core::FieldFlags::None,
                "A foot follows ground that rises or falls smoothly (a slope) with this half-life"
            )
            .AtLeast(0.001)
            .Field(
                "MaxSlopeProbeSpeedMps",
                &FootPlacementComponent::MaxSlopeProbeSpeedMps,
                core::FieldFlags::None,
                "Probed ground that moves up or down faster than this is a step, not a slope"
            )
            .AtLeast(0.0)
            .Field(
                "StraightLegRatio",
                &FootPlacementComponent::StraightLegRatio,
                core::FieldFlags::None,
                "The hips sink until a leg reaching its ground uses at most this share of its length"
            )
            .Range(0.5, 1.0)
            .Field(
                "PelvisDropMarginM",
                &FootPlacementComponent::PelvisDropMarginM,
                core::FieldFlags::None,
                "Room below MaxPelvisDropM the smoothed hips may pass through"
            )
            .AtLeast(0.0)
            .Field(
                "PelvisHalfLifeSec",
                &FootPlacementComponent::PelvisHalfLifeSec,
                core::FieldFlags::None,
                "Half-life of the spring the hips follow uneven ground with"
            )
            .AtLeast(0.001)
            .Field(
                "PelvisRiseHalfLifeSec",
                &FootPlacementComponent::PelvisRiseHalfLifeSec,
                core::FieldFlags::None,
                "The hips rise back between the steps down a slope with this half-life"
            )
            .AtLeast(0.001)
            .Build();
    return Description;
}

const core::TypeDescriptor& FootPlacementRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<FootPlacementRuntimeComponent>(
            "FootPlacementRuntime",
            "Foot IK ground targets the runtime foot probe solved (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field(
                "Active",
                &FootPlacementRuntimeComponent::Active,
                core::FieldFlags::None,
                "foot IK targets are valid this tick"
            )
            .Field(
                "Weight",
                &FootPlacementRuntimeComponent::Weight,
                core::FieldFlags::None,
                "2-bone foot IK blend weight [0..1]"
            )
            .Field(
                "PelvisHeightOffsetM",
                &FootPlacementRuntimeComponent::PelvisHeightOffsetM,
                core::FieldFlags::None,
                "vertical pelvis offset in meters for stair/slope foot reach"
            )
            .Field(
                "LeftFootTargetModel",
                &FootPlacementRuntimeComponent::LeftFootTargetModel,
                core::FieldFlags::None,
                "left foot IK target in character model space"
            )
            .Field(
                "RightFootTargetModel",
                &FootPlacementRuntimeComponent::RightFootTargetModel,
                core::FieldFlags::None,
                "right foot IK target in character model space"
            )
            .Field(
                "LeftFootNormalModel",
                &FootPlacementRuntimeComponent::LeftFootNormalModel,
                core::FieldFlags::None,
                "raycast left foot ground normal in model space"
            )
            .Field(
                "RightFootNormalModel",
                &FootPlacementRuntimeComponent::RightFootNormalModel,
                core::FieldFlags::None,
                "raycast right foot ground normal in model space"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& LocomotionInputRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LocomotionInputRuntimeComponent>(
            "LocomotionInputRuntime",
            "Posture and movement the character's physics leaves it in, for its animation (runtime only)"
        )
            .MarkRuntimeOnly()
            .EnumField("Posture", &LocomotionInputRuntimeComponent::Posture, core::FieldFlags::None, "Posture")
            .Field(
                "OnGround",
                &LocomotionInputRuntimeComponent::OnGround,
                core::FieldFlags::None,
                "The feet stand on the ground"
            )
            .Field(
                "LocomotionSpeedMps",
                &LocomotionInputRuntimeComponent::LocomotionSpeedMps,
                core::FieldFlags::None,
                "Ground speed"
            )
            .Field(
                "LocalMoveVelocityMps",
                &LocomotionInputRuntimeComponent::LocalMoveVelocityMps,
                core::FieldFlags::None,
                "Local velocity (x right, y forward)"
            )
            .Field(
                "LocalMoveInput",
                &LocomotionInputRuntimeComponent::LocalMoveInput,
                core::FieldFlags::None,
                "Local move input"
            )
            .Field(
                "Crouching",
                &LocomotionInputRuntimeComponent::Crouching,
                core::FieldFlags::None,
                "The mover crouches"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& LookAtIkComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LookAtIkComponent>("LookAtIk", "Head / neck / chest look-at IK toward a world point")
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field("Enabled", &LookAtIkComponent::Enabled, core::FieldFlags::None, "Apply head/neck/chest look-at IK")
            .Field(
                "TargetWorld",
                &LookAtIkComponent::TargetWorld,
                core::FieldFlags::None,
                "WorldPosition64 target point"
            )
            .Field("Weight", &LookAtIkComponent::Weight, core::FieldFlags::None, "Look-at IK blend weight [0..1]")
            .Field(
                "MaxYawDeg",
                &LookAtIkComponent::MaxYawDeg,
                core::FieldFlags::None,
                "Maximum horizontal head look-at cone angle (deg)"
            )
            .Field(
                "MaxPitchDeg",
                &LookAtIkComponent::MaxPitchDeg,
                core::FieldFlags::None,
                "Maximum vertical head look-at cone angle (deg)"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& HandIkComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<HandIkComponent>("HandIk", "Two-bone left / right hand IK toward model-space targets")
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field("Enabled", &HandIkComponent::Enabled, core::FieldFlags::None, "Apply 2-bone left/right hand IK")
            .Field(
                "LeftTargetModel",
                &HandIkComponent::LeftTargetModel,
                core::FieldFlags::Transient,
                "Left hand 2-bone IK target in model space"
            )
            .Field(
                "RightTargetModel",
                &HandIkComponent::RightTargetModel,
                core::FieldFlags::Transient,
                "Right hand 2-bone IK target in model space"
            )
            .Field(
                "LeftPoleModel",
                &HandIkComponent::LeftPoleModel,
                core::FieldFlags::None,
                "Left elbow pole-vector hint direction in model space"
            )
            .Field(
                "RightPoleModel",
                &HandIkComponent::RightPoleModel,
                core::FieldFlags::None,
                "Right elbow pole-vector hint direction in model space"
            )
            .Field(
                "Weight",
                &HandIkComponent::Weight,
                core::FieldFlags::Transient,
                "Hand 2-bone IK blend weight [0..1]"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& ExpressionComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ExpressionComponent>(
            "Expression",
            "VRM / Humanoid facial morph target preset weights & auto-blink"
        )
            .Requires<SkinnedMeshComponent>()
            .Field(
                "Happy",
                &ExpressionComponent::Happy,
                core::FieldFlags::None,
                "Happy / Smile expression weight [0..1]"
            )
            .Field("Angry", &ExpressionComponent::Angry, core::FieldFlags::None, "Angry expression weight [0..1]")
            .Field("Sad", &ExpressionComponent::Sad, core::FieldFlags::None, "Sad expression weight [0..1]")
            .Field("Relaxed", &ExpressionComponent::Relaxed, core::FieldFlags::None, "Relaxed expression weight [0..1]")
            .Field(
                "Surprised",
                &ExpressionComponent::Surprised,
                core::FieldFlags::None,
                "Surprised expression weight [0..1]"
            )
            .Field("Blink", &ExpressionComponent::Blink, core::FieldFlags::None, "Manual eye blink weight [0..1]")
            .Field("Aa", &ExpressionComponent::Aa, core::FieldFlags::None, "Vowel 'Aa' mouth opening weight [0..1]")
            .Field("Ih", &ExpressionComponent::Ih, core::FieldFlags::None, "Vowel 'Ih' lip-sync weight [0..1]")
            .Field("Ou", &ExpressionComponent::Ou, core::FieldFlags::None, "Vowel 'Ou' lip-sync weight [0..1]")
            .Field("Ee", &ExpressionComponent::Ee, core::FieldFlags::None, "Vowel 'Ee' lip-sync weight [0..1]")
            .Field("Oh", &ExpressionComponent::Oh, core::FieldFlags::None, "Vowel 'Oh' lip-sync weight [0..1]")
            .Field(
                "AutoBlinkEnabled",
                &ExpressionComponent::AutoBlinkEnabled,
                core::FieldFlags::None,
                "Enable deterministic periodic eye blinking"
            )
            .Field(
                "BlinkIntervalSec",
                &ExpressionComponent::BlinkIntervalSec,
                core::FieldFlags::None,
                "Time between automatic blinks, in seconds"
            )
            .AtLeast(0.4)
            .Field(
                "BlinkDurationSec",
                &ExpressionComponent::BlinkDurationSec,
                core::FieldFlags::None,
                "Duration of a single blink pulse (seconds)"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& SpringBoneComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SpringBoneComponent>(
            "SpringBone",
            "Optional VRM SpringBone secondary physics (hair / cloth / accessories) multipliers"
        )
            .Requires<SkinnedMeshComponent>()
            .Field(
                "Enabled",
                &SpringBoneComponent::Enabled,
                core::FieldFlags::None,
                "Simulate the cooked avatar spring bone chains for this entity"
            )
            .Field(
                "WindScale",
                &SpringBoneComponent::WindScale,
                core::FieldFlags::None,
                "Multiplier on the global springbone wind field force"
            )
            .Field(
                "StiffnessScale",
                &SpringBoneComponent::StiffnessScale,
                core::FieldFlags::None,
                "Multiplier on per-joint stiffness toward the animated rest direction"
            )
            .Field(
                "GravityScale",
                &SpringBoneComponent::GravityScale,
                core::FieldFlags::None,
                "Multiplier on per-joint gravity power"
            )
            .Field(
                "DragScale",
                &SpringBoneComponent::DragScale,
                core::FieldFlags::None,
                "Multiplier on per-joint drag force"
            )
            .Field(
                "AnchorInertiaScale",
                &SpringBoneComponent::AnchorInertiaScale,
                core::FieldFlags::None,
                "Multiplier on the share of a chain anchor's (head / hips) motion that turns into swing"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimatorRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimatorRuntimeComponent>(
            "AnimatorRuntime",
            "Carried animation state (runtime only, added by anim.prepare): state machine, transition pose, root "
            "motion"
        )
            .MarkRuntimeOnly()
            .Field("ActionStateName", &AnimatorRuntimeComponent::ActionStateName)
            .EnumField("TargetState", &AnimatorRuntimeComponent::TargetState)
            .Field("TargetCustomStateName", &AnimatorRuntimeComponent::TargetCustomStateName)
            .Field("UpperBodyActionName", &AnimatorRuntimeComponent::UpperBodyActionName)
            .Field("UpperBodyActionWeight", &AnimatorRuntimeComponent::UpperBodyActionWeight)
            .Field("TargetUpperBodyAction", &AnimatorRuntimeComponent::TargetUpperBodyAction)
            .Field("TargetUpperBodyWeight", &AnimatorRuntimeComponent::TargetUpperBodyWeight)
            .Field("CurrentTimeSec", &AnimatorRuntimeComponent::CurrentTimeSec)
            .Field("NormalizedPhase", &AnimatorRuntimeComponent::NormalizedPhase)
            .Field("ClockStarted", &AnimatorRuntimeComponent::ClockStarted)
            .Field("UpperBodyTimeSec", &AnimatorRuntimeComponent::UpperBodyTimeSec)
            .Field("BlinkTimerSec", &AnimatorRuntimeComponent::BlinkTimerSec)
            .Field("ExternalDriveApplied", &AnimatorRuntimeComponent::ExternalDriveApplied)
            .Field("ExternalClipPath", &AnimatorRuntimeComponent::ExternalClipPath)
            .Field("ExternalTimeSec", &AnimatorRuntimeComponent::ExternalTimeSec)
            .Field("StateInitialized", &AnimatorRuntimeComponent::StateInitialized)
            .EnumField("ActiveState", &AnimatorRuntimeComponent::ActiveState)
            .Field("ActiveCustomStateName", &AnimatorRuntimeComponent::ActiveCustomStateName)
            .Field("StateLocalTimeSec", &AnimatorRuntimeComponent::StateLocalTimeSec)
            .Field("StateMovingClip", &AnimatorRuntimeComponent::StateMovingClip)
            .Field("ActiveUpperBodyAction", &AnimatorRuntimeComponent::ActiveUpperBodyAction)
            .Field("RagdollDriven", &AnimatorRuntimeComponent::RagdollDriven)
            .Field("PendingInertialization", &AnimatorRuntimeComponent::PendingInertialization)
            .Field("AccumulatedThrottleSec", &AnimatorRuntimeComponent::AccumulatedThrottleSec)
            .Build();
    return Description;
}

const core::TypeDescriptor& SpringBoneRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SpringBoneRuntimeComponent>(
            "SpringBoneRuntime",
            "SpringBone swing carried from tick to tick (runtime only, "
            "added by anim.prepare, stepped by anim.spring_bone)"
        )
            .MarkRuntimeOnly()
            .Field(
                "Simulation.SimInitialized",
                &SpringBoneRuntimeComponent::Simulation,
                &SpringBoneSimState::SimInitialized
            )
            .Field("Simulation.ResetCount", &SpringBoneRuntimeComponent::Simulation, &SpringBoneSimState::ResetCount)
            .Build();
    return Description;
}

const core::TypeDescriptor& SkinnedMeshRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SkinnedMeshRuntimeComponent>(
            "SkinnedMeshRuntime",
            "What the animation shows this tick (runtime only, added by anim.prepare): skinning matrices, morph "
            "weights, avatar"
        )
            .MarkRuntimeOnly()
            .Field("ShowsLeaderPose", &SkinnedMeshRuntimeComponent::ShowsLeaderPose)
            .Build();
    return Description;
}

void ResolveTargetState(
    const AnimatorComponent& Animator,
    const AnimationGraphPlayerComponent* GraphPlayer,
    LocomotionAnimationState Posture,
    AnimatorRuntimeComponent& Run
) {
    if (Posture != LocomotionAnimationState::Grounded && Posture != LocomotionAnimationState::CustomState) {
        Run.ActionStateName.clear();
        Run.ActionRestart = false;
        Run.TargetState = Posture;
        Run.TargetCustomStateName.clear();
    } else if (!Run.ActionStateName.empty()) {
        Run.TargetState = LocomotionAnimationState::CustomState;
        Run.TargetCustomStateName = Run.ActionStateName;
    } else if (GraphPlayer != nullptr && !GraphPlayer->CustomStateName.empty()) {
        Run.TargetState = LocomotionAnimationState::CustomState;
        Run.TargetCustomStateName = GraphPlayer->CustomStateName;
    } else {
        Run.TargetState = LocomotionAnimationState::Grounded;
        Run.TargetCustomStateName.clear();
    }
    if (!Run.UpperBodyActionName.empty()) {
        Run.TargetUpperBodyAction = Run.UpperBodyActionName;
        Run.TargetUpperBodyWeight = Run.UpperBodyActionWeight;
    } else {
        Run.TargetUpperBodyAction = Animator.UpperBodyAction;
        Run.TargetUpperBodyWeight = Animator.UpperBodyWeight;
    }
}

const core::TypeDescriptor& AnimationActionRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationActionRequest>(
            "AnimationActionRequest",
            "Plays a graph state once on Target (a roll, a hit reaction), then follows its on_finish"
        )
            .Field("Target", &AnimationActionRequest::Target, core::FieldFlags::None, "Entity with an Animator")
            .Field("StateName", &AnimationActionRequest::StateName, core::FieldFlags::None, "Graph state name")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationUpperBodyActionRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationUpperBodyActionRequest>(
            "AnimationUpperBodyActionRequest",
            "Plays an upper-body layer once on Target over its Animator's UpperBodyAction"
        )
            .Field(
                "Target",
                &AnimationUpperBodyActionRequest::Target,
                core::FieldFlags::None,
                "Entity with an Animator"
            )
            .Field(
                "ActionName",
                &AnimationUpperBodyActionRequest::ActionName,
                core::FieldFlags::None,
                "Graph upper-body layer name or clip path"
            )
            .Field("Weight", &AnimationUpperBodyActionRequest::Weight, core::FieldFlags::None, "Layer weight")
            .Range(0.0, 1.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationExternalDriveRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationExternalDriveRequest>(
            "AnimationExternalDriveRequest",
            "Plays ClipPath at TimeSec on Target for this tick instead of its Animator (an external clock)"
        )
            .Field("Target", &AnimationExternalDriveRequest::Target, core::FieldFlags::None, "Driven entity")
            .Field("ClipPath", &AnimationExternalDriveRequest::ClipPath, core::FieldFlags::None, "Clip asset path")
            .Field("TimeSec", &AnimationExternalDriveRequest::TimeSec, core::FieldFlags::None, "Clip time")
            .Field("Cut", &AnimationExternalDriveRequest::Cut, core::FieldFlags::None, "The time jumped (a seek)")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationRagdollPoseRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationRagdollPoseRequest>(
            "AnimationRagdollPoseRequest",
            "Limb world poses of an active ragdoll after this tick's physics step"
        )
            .Field("Target", &AnimationRagdollPoseRequest::Target, core::FieldFlags::None, "Entity with a Ragdoll")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationNotifyMessage::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationNotifyMessage>("AnimationNotifyMessage", "A clip notify that fired this tick")
            .Field("Source", &AnimationNotifyMessage::Source, core::FieldFlags::None, "Animated entity")
            .Field("EventName", &AnimationNotifyMessage::EventName, core::FieldFlags::None, "Notify name")
            .Field(
                "NormalizedPhase",
                &AnimationNotifyMessage::NormalizedPhase,
                core::FieldFlags::None,
                "Locomotion phase [0..1] when it fired"
            )
            .Field(
                "LocomotionSpeedMps",
                &AnimationNotifyMessage::LocomotionSpeedMps,
                core::FieldFlags::None,
                "Planar speed when it fired"
            )
            .Build();
    return Description;
}

}  // namespace plana::anim
