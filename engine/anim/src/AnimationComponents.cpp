#include "plana/anim/AnimationComponents.h"

#include <array>
#include <span>

#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/anim/SpringBoneRuntimeComponent.h"

namespace plana::anim {

const core::TypeDescriptor& SkinnedMeshComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;

    static const core::TypeDescriptor Description =
        core::TypeBuilder<SkinnedMeshComponent>(
            "SkinnedMesh",
            "Skinning of the entity's Mesh (a skinned model): skeleton and humanoid avatar"
        )
            .Requires<world::MeshComponent>()
            .Field(
                "SkeletonAssetPath",
                &SkinnedMeshComponent::SkeletonAssetPath,
                ReplicatedDefault,
                "Logical cooked skeleton path"
            )
            .Field(
                "AvatarAssetPath",
                &SkinnedMeshComponent::AvatarAssetPath,
                core::FieldFlags::Default,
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
                core::FieldFlags::Default | core::FieldFlags::Replicated,
                "Entity (Uuid) whose pose and bone palette this one shows (zero copy; skeletons must match)"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimatorComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;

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
                core::FieldFlags::Default,
                "Animation playback rate multiplier"
            )
            .Field(
                "StartTimeSec",
                &AnimatorComponent::StartTimeSec,
                core::FieldFlags::Default,
                "Clip time the entity starts at (its animation clock begins here)"
            )
            .Field(
                "TransitionHalfLifeSec",
                &AnimatorComponent::TransitionHalfLifeSec,
                core::FieldFlags::Default,
                "State change: seconds for the offset to the old pose to halve (0 = cut)"
            )
            .Field(
                "UpperBodyAction",
                &AnimatorComponent::UpperBodyAction,
                ReplicatedDefault,
                "Upper-body masked/additive layer: a clip path, or a layer of the graph player's profile"
            )
            .Field(
                "UpperBodyWeight",
                &AnimatorComponent::UpperBodyWeight,
                ReplicatedDefault,
                "Upper-body layer blend weight [0..1]"
            )
            .Field(
                "EnableRootMotion",
                &AnimatorComponent::EnableRootMotion,
                core::FieldFlags::Default,
                "Extract horizontal root displacement from clip"
            )
            .Field(
                "Playing",
                &AnimatorComponent::Playing,
                core::FieldFlags::Default,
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
                                                            core::FieldFlags::Default | core::FieldFlags::Replicated,
                                                            "Clip the Animator plays"
                                                        )
                                                        .Field(
                                                            "Looping",
                                                            &AnimationClipPlayerComponent::Looping,
                                                            core::FieldFlags::Default,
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
                core::FieldFlags::Default | core::FieldFlags::Replicated,
                "Animation graph file (*.animgraph.json), e.g. "
                "engine://animation_graphs/humanoid_blend_space.animgraph.json"
            )
            .Field(
                "CustomStateName",
                &AnimationGraphPlayerComponent::CustomStateName,
                core::FieldFlags::Default,
                "Graph state kept while grounded (empty = locomotion blend space); actions, jumps and ragdoll play "
                "over it"
            )
            .Field(
                "OverrideClipPath",
                &AnimationGraphPlayerComponent::OverrideClipPath,
                core::FieldFlags::Default,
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
                core::FieldFlags::Default,
                "Probe the ground and apply foot placement / pelvis compensation"
            )
            .Field(
                "RayUpMarginM",
                &FootPlacementComponent::RayUpMarginM,
                core::FieldFlags::Default,
                "Upward raycast start margin above animated ankle (meters)"
            )
            .AtLeast(0.1)
            .Field(
                "RayDownMarginM",
                &FootPlacementComponent::RayDownMarginM,
                core::FieldFlags::Default,
                "Downward raycast reach below character root (meters)"
            )
            .AtLeast(0.1)
            .Field(
                "SoleHeightM",
                &FootPlacementComponent::SoleHeightM,
                core::FieldFlags::Default,
                "Vertical ankle-to-sole thickness (meters)"
            )
            .AtLeast(0.0)
            .Field(
                "MaxPelvisDropM",
                &FootPlacementComponent::MaxPelvisDropM,
                core::FieldFlags::Default,
                "Maximum downward pelvis compensation (meters)"
            )
            .AtLeast(0.0)
            .Field(
                "MaxPelvisRaiseM",
                &FootPlacementComponent::MaxPelvisRaiseM,
                core::FieldFlags::Default,
                "Maximum upward pelvis compensation clamp (meters)"
            )
            .AtLeast(0.0)
            .Field(
                "PelvisInterpSpeed",
                &FootPlacementComponent::PelvisInterpSpeed,
                core::FieldFlags::Default,
                "Exponential smoothing rate for pelvis height offset"
            )
            .AtLeast(1.0)
            .Field(
                "KneeSwivelAngleDeg",
                &FootPlacementComponent::KneeSwivelAngleDeg,
                core::FieldFlags::Default,
                "Outward knee pole-vector swivel bias (degrees)"
            )
            .Field(
                "MaxSpeedMps",
                &FootPlacementComponent::MaxSpeedMps,
                core::FieldFlags::Default,
                "Planar speed cutoff above which foot placement blends out (m/s)"
            )
            .AtLeast(0.5)
            .Field(
                "BlendOutSpeed",
                &FootPlacementComponent::BlendOutSpeed,
                core::FieldFlags::Default,
                "Blend-out rate when airborne or above max speed (1/s)"
            )
            .AtLeast(0.5)
            .Field(
                "GroundHalfLifeSec",
                &FootPlacementComponent::GroundHalfLifeSec,
                core::FieldFlags::Default,
                "A foot eases onto a ground that stepped (a stair edge) with this half-life"
            )
            .AtLeast(0.001)
            .Field(
                "SlopeHalfLifeSec",
                &FootPlacementComponent::SlopeHalfLifeSec,
                core::FieldFlags::Default,
                "A foot follows ground that rises or falls smoothly (a slope) with this half-life"
            )
            .AtLeast(0.001)
            .Field(
                "MaxSlopeProbeSpeedMps",
                &FootPlacementComponent::MaxSlopeProbeSpeedMps,
                core::FieldFlags::Default,
                "Probed ground that moves up or down faster than this is a step, not a slope"
            )
            .AtLeast(0.0)
            .Field(
                "StraightLegRatio",
                &FootPlacementComponent::StraightLegRatio,
                core::FieldFlags::Default,
                "The hips sink until a leg reaching its ground uses at most this share of its length"
            )
            .Range(0.5, 1.0)
            .Field(
                "PelvisDropMarginM",
                &FootPlacementComponent::PelvisDropMarginM,
                core::FieldFlags::Default,
                "Room below MaxPelvisDropM the smoothed hips may pass through"
            )
            .AtLeast(0.0)
            .Field(
                "PelvisHalfLifeSec",
                &FootPlacementComponent::PelvisHalfLifeSec,
                core::FieldFlags::Default,
                "Half-life of the spring the hips follow uneven ground with"
            )
            .AtLeast(0.001)
            .Field(
                "PelvisRiseHalfLifeSec",
                &FootPlacementComponent::PelvisRiseHalfLifeSec,
                core::FieldFlags::Default,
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
                core::FieldFlags::Inspectable,
                "foot IK targets are valid this tick"
            )
            .Field(
                "Weight",
                &FootPlacementRuntimeComponent::Weight,
                core::FieldFlags::Inspectable,
                "2-bone foot IK blend weight [0..1]"
            )
            .Field(
                "PelvisHeightOffsetM",
                &FootPlacementRuntimeComponent::PelvisHeightOffsetM,
                core::FieldFlags::Inspectable,
                "vertical pelvis offset in meters for stair/slope foot reach"
            )
            .Field(
                "LeftFootTargetModel",
                &FootPlacementRuntimeComponent::LeftFootTargetModel,
                core::FieldFlags::Inspectable,
                "left foot IK target in character model space"
            )
            .Field(
                "RightFootTargetModel",
                &FootPlacementRuntimeComponent::RightFootTargetModel,
                core::FieldFlags::Inspectable,
                "right foot IK target in character model space"
            )
            .Field(
                "LeftFootNormalModel",
                &FootPlacementRuntimeComponent::LeftFootNormalModel,
                core::FieldFlags::Inspectable,
                "raycast left foot ground normal in model space"
            )
            .Field(
                "RightFootNormalModel",
                &FootPlacementRuntimeComponent::RightFootNormalModel,
                core::FieldFlags::Inspectable,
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
            .EnumField("Posture", &LocomotionInputRuntimeComponent::Posture, core::FieldFlags::Inspectable, "Posture")
            .Field(
                "OnGround",
                &LocomotionInputRuntimeComponent::OnGround,
                core::FieldFlags::Inspectable,
                "The feet stand on the ground"
            )
            .Field(
                "LocomotionSpeedMps",
                &LocomotionInputRuntimeComponent::LocomotionSpeedMps,
                core::FieldFlags::Inspectable,
                "Ground speed"
            )
            .Field(
                "LocalMoveVelocityMps",
                &LocomotionInputRuntimeComponent::LocalMoveVelocityMps,
                core::FieldFlags::Inspectable,
                "Local velocity (x right, y forward)"
            )
            .Field(
                "LocalMoveInput",
                &LocomotionInputRuntimeComponent::LocalMoveInput,
                core::FieldFlags::Inspectable,
                "Local move input"
            )
            .Field(
                "Crouching",
                &LocomotionInputRuntimeComponent::Crouching,
                core::FieldFlags::Inspectable,
                "The mover crouches"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& LookAtIkComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LookAtIkComponent>("LookAtIk", "Head / neck / chest look-at IK toward a world point")
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field(
                "Enabled",
                &LookAtIkComponent::Enabled,
                core::FieldFlags::Default,
                "Apply head/neck/chest look-at IK"
            )
            .Field(
                "TargetWorld",
                &LookAtIkComponent::TargetWorld,
                core::FieldFlags::Default,
                "WorldPosition64 target point"
            )
            .Field("Weight", &LookAtIkComponent::Weight, core::FieldFlags::Default, "Look-at IK blend weight [0..1]")
            .Field(
                "MaxYawDeg",
                &LookAtIkComponent::MaxYawDeg,
                core::FieldFlags::Default,
                "Maximum horizontal head look-at cone angle (deg)"
            )
            .Field(
                "MaxPitchDeg",
                &LookAtIkComponent::MaxPitchDeg,
                core::FieldFlags::Default,
                "Maximum vertical head look-at cone angle (deg)"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& HandIkComponent::DescribeType() {
    constexpr core::FieldFlags RuntimeTunable = core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable;

    static const core::TypeDescriptor Description =
        core::TypeBuilder<HandIkComponent>("HandIk", "Two-bone left / right hand IK toward model-space targets")
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field("Enabled", &HandIkComponent::Enabled, core::FieldFlags::Default, "Apply 2-bone left/right hand IK")
            .Field(
                "LeftTargetModel",
                &HandIkComponent::LeftTargetModel,
                RuntimeTunable,
                "Left hand 2-bone IK target in model space"
            )
            .Field(
                "RightTargetModel",
                &HandIkComponent::RightTargetModel,
                RuntimeTunable,
                "Right hand 2-bone IK target in model space"
            )
            .Field(
                "LeftPoleModel",
                &HandIkComponent::LeftPoleModel,
                core::FieldFlags::Default,
                "Left elbow pole-vector hint direction in model space"
            )
            .Field(
                "RightPoleModel",
                &HandIkComponent::RightPoleModel,
                core::FieldFlags::Default,
                "Right elbow pole-vector hint direction in model space"
            )
            .Field("Weight", &HandIkComponent::Weight, RuntimeTunable, "Hand 2-bone IK blend weight [0..1]")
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
                core::FieldFlags::Default,
                "Happy / Smile expression weight [0..1]"
            )
            .Field("Angry", &ExpressionComponent::Angry, core::FieldFlags::Default, "Angry expression weight [0..1]")
            .Field("Sad", &ExpressionComponent::Sad, core::FieldFlags::Default, "Sad expression weight [0..1]")
            .Field(
                "Relaxed",
                &ExpressionComponent::Relaxed,
                core::FieldFlags::Default,
                "Relaxed expression weight [0..1]"
            )
            .Field(
                "Surprised",
                &ExpressionComponent::Surprised,
                core::FieldFlags::Default,
                "Surprised expression weight [0..1]"
            )
            .Field("Blink", &ExpressionComponent::Blink, core::FieldFlags::Default, "Manual eye blink weight [0..1]")
            .Field("Aa", &ExpressionComponent::Aa, core::FieldFlags::Default, "Vowel 'Aa' mouth opening weight [0..1]")
            .Field("Ih", &ExpressionComponent::Ih, core::FieldFlags::Default, "Vowel 'Ih' lip-sync weight [0..1]")
            .Field("Ou", &ExpressionComponent::Ou, core::FieldFlags::Default, "Vowel 'Ou' lip-sync weight [0..1]")
            .Field("Ee", &ExpressionComponent::Ee, core::FieldFlags::Default, "Vowel 'Ee' lip-sync weight [0..1]")
            .Field("Oh", &ExpressionComponent::Oh, core::FieldFlags::Default, "Vowel 'Oh' lip-sync weight [0..1]")
            .Field(
                "AutoBlinkEnabled",
                &ExpressionComponent::AutoBlinkEnabled,
                core::FieldFlags::Default,
                "Enable deterministic periodic eye blinking"
            )
            .Field(
                "BlinkIntervalSec",
                &ExpressionComponent::BlinkIntervalSec,
                core::FieldFlags::Default,
                "Time between automatic blinks, in seconds"
            )
            .AtLeast(0.4)
            .Field(
                "BlinkDurationSec",
                &ExpressionComponent::BlinkDurationSec,
                core::FieldFlags::Default,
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
                core::FieldFlags::Default,
                "Simulate the cooked avatar spring bone chains for this entity"
            )
            .Field(
                "WindScale",
                &SpringBoneComponent::WindScale,
                core::FieldFlags::Default,
                "Multiplier on the global springbone wind field force"
            )
            .Field(
                "StiffnessScale",
                &SpringBoneComponent::StiffnessScale,
                core::FieldFlags::Default,
                "Multiplier on per-joint stiffness toward the animated rest direction"
            )
            .Field(
                "GravityScale",
                &SpringBoneComponent::GravityScale,
                core::FieldFlags::Default,
                "Multiplier on per-joint gravity power"
            )
            .Field(
                "DragScale",
                &SpringBoneComponent::DragScale,
                core::FieldFlags::Default,
                "Multiplier on per-joint drag force"
            )
            .Field(
                "AnchorInertiaScale",
                &SpringBoneComponent::AnchorInertiaScale,
                core::FieldFlags::Default,
                "Multiplier on the share of a chain anchor's (head / hips) motion that turns into swing"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimatorRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimatorRuntimeComponent>(
            "AnimatorRuntime",
            "Carried animation state (runtime only, added by anim.prepare): state machine, transition pose, root "
            "motion"
        )
            .MarkRuntimeOnly()
            .Field("ActionStateName", &AnimatorRuntimeComponent::ActionStateName, TelemetryFlags)
            .EnumField("TargetState", &AnimatorRuntimeComponent::TargetState, TelemetryFlags)
            .Field("TargetCustomStateName", &AnimatorRuntimeComponent::TargetCustomStateName, TelemetryFlags)
            .Field("UpperBodyActionName", &AnimatorRuntimeComponent::UpperBodyActionName, TelemetryFlags)
            .Field("UpperBodyActionWeight", &AnimatorRuntimeComponent::UpperBodyActionWeight, TelemetryFlags)
            .Field("TargetUpperBodyAction", &AnimatorRuntimeComponent::TargetUpperBodyAction, TelemetryFlags)
            .Field("TargetUpperBodyWeight", &AnimatorRuntimeComponent::TargetUpperBodyWeight, TelemetryFlags)
            .Field("CurrentTimeSec", &AnimatorRuntimeComponent::CurrentTimeSec, TelemetryFlags)
            .Field("NormalizedPhase", &AnimatorRuntimeComponent::NormalizedPhase, TelemetryFlags)
            .Field("ClockStarted", &AnimatorRuntimeComponent::ClockStarted, TelemetryFlags)
            .Field("UpperBodyTimeSec", &AnimatorRuntimeComponent::UpperBodyTimeSec, TelemetryFlags)
            .Field("BlinkTimerSec", &AnimatorRuntimeComponent::BlinkTimerSec, TelemetryFlags)
            .Field("ExternalDriveApplied", &AnimatorRuntimeComponent::ExternalDriveApplied, TelemetryFlags)
            .Field("ExternalClipPath", &AnimatorRuntimeComponent::ExternalClipPath, TelemetryFlags)
            .Field("ExternalTimeSec", &AnimatorRuntimeComponent::ExternalTimeSec, TelemetryFlags)
            .Field("StateInitialized", &AnimatorRuntimeComponent::StateInitialized, TelemetryFlags)
            .EnumField("ActiveState", &AnimatorRuntimeComponent::ActiveState, TelemetryFlags)
            .Field("ActiveCustomStateName", &AnimatorRuntimeComponent::ActiveCustomStateName, TelemetryFlags)
            .Field("StateLocalTimeSec", &AnimatorRuntimeComponent::StateLocalTimeSec, TelemetryFlags)
            .Field("StateMovingClip", &AnimatorRuntimeComponent::StateMovingClip, TelemetryFlags)
            .Field("ActiveUpperBodyAction", &AnimatorRuntimeComponent::ActiveUpperBodyAction, TelemetryFlags)
            .Field("RagdollDriven", &AnimatorRuntimeComponent::RagdollDriven, TelemetryFlags)
            .Field("PendingInertialization", &AnimatorRuntimeComponent::PendingInertialization, TelemetryFlags)
            .Field("AccumulatedThrottleSec", &AnimatorRuntimeComponent::AccumulatedThrottleSec, TelemetryFlags)
            .Build();
    return Description;
}

const core::TypeDescriptor& SpringBoneRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description = core::TypeBuilder<SpringBoneRuntimeComponent>(
                                                        "SpringBoneRuntime",
                                                        "SpringBone swing carried from tick to tick (runtime only, "
                                                        "added by anim.prepare, stepped by anim.spring_bone)"
    )
                                                        .MarkRuntimeOnly()
                                                        .Field(
                                                            "Simulation.SimInitialized",
                                                            &SpringBoneRuntimeComponent::Simulation,
                                                            &SpringBoneSimState::SimInitialized,
                                                            core::FieldFlags::Inspectable
                                                        )
                                                        .Field(
                                                            "Simulation.ResetCount",
                                                            &SpringBoneRuntimeComponent::Simulation,
                                                            &SpringBoneSimState::ResetCount,
                                                            core::FieldFlags::Inspectable
                                                        )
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
            .Field("ShowsLeaderPose", &SkinnedMeshRuntimeComponent::ShowsLeaderPose, core::FieldFlags::Inspectable)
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
            .Field("Target", &AnimationActionRequest::Target, core::FieldFlags::Default, "Entity with an Animator")
            .Field("StateName", &AnimationActionRequest::StateName, core::FieldFlags::Default, "Graph state name")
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
                core::FieldFlags::Default,
                "Entity with an Animator"
            )
            .Field(
                "ActionName",
                &AnimationUpperBodyActionRequest::ActionName,
                core::FieldFlags::Default,
                "Graph upper-body layer name or clip path"
            )
            .Field("Weight", &AnimationUpperBodyActionRequest::Weight, core::FieldFlags::Default, "Layer weight")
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
            .Field("Target", &AnimationExternalDriveRequest::Target, core::FieldFlags::Default, "Driven entity")
            .Field("ClipPath", &AnimationExternalDriveRequest::ClipPath, core::FieldFlags::Default, "Clip asset path")
            .Field("TimeSec", &AnimationExternalDriveRequest::TimeSec, core::FieldFlags::Default, "Clip time")
            .Field("Cut", &AnimationExternalDriveRequest::Cut, core::FieldFlags::Default, "The time jumped (a seek)")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationRagdollPoseRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationRagdollPoseRequest>(
            "AnimationRagdollPoseRequest",
            "Limb world poses of an active ragdoll after this tick's physics step"
        )
            .Field("Target", &AnimationRagdollPoseRequest::Target, core::FieldFlags::Default, "Entity with a Ragdoll")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationNotifyMessage::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationNotifyMessage>("AnimationNotifyMessage", "A clip notify that fired this tick")
            .Field("Source", &AnimationNotifyMessage::Source, core::FieldFlags::Default, "Animated entity")
            .Field("EventName", &AnimationNotifyMessage::EventName, core::FieldFlags::Default, "Notify name")
            .Field(
                "NormalizedPhase",
                &AnimationNotifyMessage::NormalizedPhase,
                core::FieldFlags::Default,
                "Locomotion phase [0..1] when it fired"
            )
            .Field(
                "LocomotionSpeedMps",
                &AnimationNotifyMessage::LocomotionSpeedMps,
                core::FieldFlags::Default,
                "Planar speed when it fired"
            )
            .Build();
    return Description;
}

}  // namespace plana::anim
