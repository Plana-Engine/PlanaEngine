#include "plana/anim/AnimationComponents.h"

#include <array>
#include <span>

#include "plana/anim/AnimationCacheRuntimeComponent.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/anim/SpringBoneRuntimeComponent.h"

namespace plana::anim {

const core::TypeDescriptor& SkinnedMeshComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SkinnedMeshComponent>(
            "Skinning of the entity's Mesh (a skinned model): skeleton and humanoid avatar"
        )
            .Requires<world::MeshComponent>()
            .Field("SkeletonAssetPath", &SkinnedMeshComponent::SkeletonAssetPath)
            .Describe("Logical cooked skeleton path")
            .Field("AvatarAssetPath", &SkinnedMeshComponent::AvatarAssetPath)
            .Describe("Optional .avatar.json path (auto-resolved from skeleton if empty)")
            .Build();
    return Description;
}

const core::TypeDescriptor& LeaderPoseComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LeaderPoseComponent>(
            "The SkinnedMesh shows the pose of Leader (an outfit part following the body), sharing its bone palette"
        )
            .Requires<SkinnedMeshComponent>()
            .Field("Leader", &LeaderPoseComponent::Leader)
            .Describe("Entity (Uuid) whose pose and bone palette this one shows (zero copy; skeletons must match)")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimatorComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimatorComponent>(
            "Playback speed, clock, state transitions, upper-body layer and root motion of the entity's clip or graph "
            "player"
        )
            .Requires<SkinnedMeshComponent>()
            .MarkRootOnly()
            .Field("PlaybackSpeedScale", &AnimatorComponent::PlaybackSpeedScale)
            .Describe("Animation playback rate multiplier")
            .Field("StartTimeSec", &AnimatorComponent::StartTimeSec)
            .Describe("Clip time the entity starts at (its animation clock begins here)")
            .Field("TransitionHalfLifeSec", &AnimatorComponent::TransitionHalfLifeSec)
            .Describe("State change: seconds for the offset to the old pose to halve (0 = cut)")
            .Field("UpperBodyAction", &AnimatorComponent::UpperBodyAction)
            .Describe(
                "Upper-body masked/additive layer: a clip path, or an upper body layer of the graph player's graph"
            )
            .Field("UpperBodyWeight", &AnimatorComponent::UpperBodyWeight)
            .Describe("Upper-body layer blend weight [0..1]")
            .Field("Playing", &AnimatorComponent::Playing)
            .Describe("Advance animation time on fixed ticks")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationClipPlayerComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationClipPlayerComponent>("The Animator plays one clip (posed characters, timelines)")
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field("ClipAssetPath", &AnimationClipPlayerComponent::ClipAssetPath)
            .Describe("Clip the Animator plays")
            .Field("Looping", &AnimationClipPlayerComponent::Looping)
            .Describe("Wrap clip playback at duration boundary")
            .Field("ExtractRootMotion", &AnimationClipPlayerComponent::ExtractRootMotion)
            .Describe("The clip moves and turns the entity (graph players: ExtractRootMotion of the state)")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationGraphPlayerComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationGraphPlayerComponent>(
            "The Animator plays an animation graph (locomotion blend space or motion matching, states, actions)"
        )
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .ConflictsWith<AnimationClipPlayerComponent>()
            .Field("Graph", &AnimationGraphPlayerComponent::Graph)
            .Describe(
                "Animation graph file (*.animgraph.json), e.g. "
                "engine://animation_graphs/humanoid_blend_space.animgraph.json"
            )
            .Field("CustomStateName", &AnimationGraphPlayerComponent::CustomStateName)
            .Describe(
                "Graph state kept while grounded (empty = locomotion blend space); actions, jumps and ragdoll play "
                "over it"
            )
            .Field("OverrideClipPath", &AnimationGraphPlayerComponent::OverrideClipPath)
            .Describe("Clip played for CustomStateName when the graph has no state of that name")
            .Build();
    return Description;
}

const core::TypeDescriptor& FootPlacementRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<FootPlacementRuntimeComponent>(
            "The ground under the feet of a character that an animation graph moves"
        )
            .Field("Active", &FootPlacementRuntimeComponent::Active)
            .Describe("foot IK targets are valid this tick")
            .Field("Weight", &FootPlacementRuntimeComponent::Weight)
            .Describe("2-bone foot IK blend weight [0..1]")
            .Field("PelvisHeightOffsetM", &FootPlacementRuntimeComponent::PelvisHeightOffsetM)
            .Describe("vertical pelvis offset in meters for stair/slope foot reach")
            .Field("LeftFootGroundModelM", &FootPlacementRuntimeComponent::LeftFootGroundModelM)
            .Describe("ground under the left foot in character model space")
            .Field("RightFootGroundModelM", &FootPlacementRuntimeComponent::RightFootGroundModelM)
            .Describe("ground under the right foot in character model space")
            .Field("LeftFootModelNormal", &FootPlacementRuntimeComponent::LeftFootModelNormal)
            .Describe("raycast left foot ground normal in model space")
            .Field("RightFootModelNormal", &FootPlacementRuntimeComponent::RightFootModelNormal)
            .Describe("raycast right foot ground normal in model space")
            .Build();
    return Description;
}

const core::TypeDescriptor& LocomotionInputRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LocomotionInputRuntimeComponent>(
            "Posture and movement the character's physics leaves it in, for its animation (runtime only)"
        )
            .Field("Posture", &LocomotionInputRuntimeComponent::Posture)
            .Describe("Posture")
            .Field("OnGround", &LocomotionInputRuntimeComponent::OnGround)
            .Describe("The feet stand on the ground")
            .Field("LocomotionSpeedMps", &LocomotionInputRuntimeComponent::LocomotionSpeedMps)
            .Describe("Ground speed")
            .Field("LocalMoveVelocityXzMps", &LocomotionInputRuntimeComponent::LocalMoveVelocityXzMps)
            .Describe("Local ground velocity: x right, y = local z (forward is -y)")
            .Field("LocalMoveInput", &LocomotionInputRuntimeComponent::LocalMoveInput)
            .Describe("Local move input")
            .Field("AskedSpeedMps", &LocomotionInputRuntimeComponent::AskedSpeedMps)
            .Describe("Speed that the move input asks for")
            .Field("LocalFacingYawRad", &LocomotionInputRuntimeComponent::LocalFacingYawRad)
            .Describe("Turn left to the asked facing; empty when the mover faces its move")
            .Field("Crouching", &LocomotionInputRuntimeComponent::Crouching)
            .Describe("The mover crouches")
            .Field("Falling", &LocomotionInputRuntimeComponent::Falling)
            .Describe("The mover left the ground without a jump, or is past the top of one")
            .Field("VerticalSpeedMps", &LocomotionInputRuntimeComponent::VerticalSpeedMps)
            .Describe("Speed up, or down when negative")
            .Build();
    return Description;
}

const core::TypeDescriptor& LookAtIkComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LookAtIkComponent>("Head / neck / chest look-at IK toward a world point")
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field("TargetWorldPosition", &LookAtIkComponent::TargetWorldPosition)
            .Describe("WorldPosition64 target point")
            .Field("Weight", &LookAtIkComponent::Weight)
            .Describe("Look-at IK blend weight [0..1]; 0 turns it off")
            .Field("MaxYawDeg", &LookAtIkComponent::MaxYawDeg)
            .Describe("Maximum horizontal head look-at cone angle (deg)")
            .Field("MaxPitchDeg", &LookAtIkComponent::MaxPitchDeg)
            .Describe("Maximum vertical head look-at cone angle (deg)")
            .Build();
    return Description;
}

const core::TypeDescriptor& HandIkComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<HandIkComponent>("Two-bone left / right hand IK toward model-space targets")
            .Requires<SkinnedMeshComponent, AnimatorComponent>()
            .Field("LeftTargetModelM", &HandIkComponent::LeftTargetModelM)
            .Transient()
            .Describe("Left hand 2-bone IK target in model space")
            .Field("RightTargetModelM", &HandIkComponent::RightTargetModelM)
            .Transient()
            .Describe("Right hand 2-bone IK target in model space")
            .Field("LeftPoleModelDirection", &HandIkComponent::LeftPoleModelDirection)
            .Describe("Left elbow pole-vector hint direction in model space")
            .Field("RightPoleModelDirection", &HandIkComponent::RightPoleModelDirection)
            .Describe("Right elbow pole-vector hint direction in model space")
            .Field("Weight", &HandIkComponent::Weight)
            .Describe("Hand 2-bone IK blend weight [0..1]; 0 turns it off")
            .Build();
    return Description;
}

const core::TypeDescriptor& ExpressionComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ExpressionComponent>("VRM / Humanoid facial morph target preset weights & auto-blink")
            .Requires<SkinnedMeshComponent>()
            .Field("HappyWeight", &ExpressionComponent::HappyWeight)
            .Describe("Happy / Smile expression weight [0..1]")
            .Field("AngryWeight", &ExpressionComponent::AngryWeight)
            .Describe("Angry expression weight [0..1]")
            .Field("SadWeight", &ExpressionComponent::SadWeight)
            .Describe("Sad expression weight [0..1]")
            .Field("RelaxedWeight", &ExpressionComponent::RelaxedWeight)
            .Describe("Relaxed expression weight [0..1]")
            .Field("SurprisedWeight", &ExpressionComponent::SurprisedWeight)
            .Describe("Surprised expression weight [0..1]")
            .Field("BlinkWeight", &ExpressionComponent::BlinkWeight)
            .Describe("Manual eye blink weight [0..1]")
            .Field("AaWeight", &ExpressionComponent::AaWeight)
            .Describe("Vowel 'Aa' mouth opening weight [0..1]")
            .Field("IhWeight", &ExpressionComponent::IhWeight)
            .Describe("Vowel 'Ih' lip-sync weight [0..1]")
            .Field("OuWeight", &ExpressionComponent::OuWeight)
            .Describe("Vowel 'Ou' lip-sync weight [0..1]")
            .Field("EeWeight", &ExpressionComponent::EeWeight)
            .Describe("Vowel 'Ee' lip-sync weight [0..1]")
            .Field("OhWeight", &ExpressionComponent::OhWeight)
            .Describe("Vowel 'Oh' lip-sync weight [0..1]")
            .Field("PupilScale", &ExpressionComponent::PupilScale)
            .Describe("Size of the pupil: small when startled, large when moved")
            .Range(0.5, 1.5)
            .Field("EyeCatchlightStrength", &ExpressionComponent::EyeCatchlightStrength)
            .Describe("Brightness of the light mirrored in the eye: 0 = lifeless eyes")
            .Range(0.0, 1.0)
            .Field("EyeTrembleStrength", &ExpressionComponent::EyeTrembleStrength)
            .Describe("How much the light in the eye trembles, as if tears were welling up")
            .Range(0.0, 1.0)
            .Field("AutoBlinkEnabled", &ExpressionComponent::AutoBlinkEnabled)
            .Describe("Enable deterministic periodic eye blinking")
            .Field("BlinkIntervalSec", &ExpressionComponent::BlinkIntervalSec)
            .Describe("Time between automatic blinks, in seconds")
            .AtLeast(0.4)
            .Field("BlinkDurationSec", &ExpressionComponent::BlinkDurationSec)
            .Describe("Duration of a single blink pulse (seconds)")
            .Build();
    return Description;
}

const core::TypeDescriptor& SpringBoneComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SpringBoneComponent>(
            "Optional VRM SpringBone secondary physics (hair / cloth / accessories) multipliers"
        )
            .Requires<SkinnedMeshComponent>()
            .Field("Enabled", &SpringBoneComponent::Enabled)
            .Describe("Simulate the cooked avatar spring bone chains for this entity")
            .Field("WindScale", &SpringBoneComponent::WindScale)
            .Describe("Multiplier on the global springbone wind field force")
            .Field("HeadwindStrength", &SpringBoneComponent::HeadwindStrength)
            .Describe("Push of the air on the front of the character, for one that runs on the spot; 0.4 is a run")
            .Field("StiffnessScale", &SpringBoneComponent::StiffnessScale)
            .Describe("Multiplier on per-joint stiffness toward the animated rest direction")
            .Field("GravityScale", &SpringBoneComponent::GravityScale)
            .Describe("Multiplier on per-joint gravity power")
            .Field("DragScale", &SpringBoneComponent::DragScale)
            .Describe("Multiplier on per-joint drag force")
            .Field("AnchorInertiaScale", &SpringBoneComponent::AnchorInertiaScale)
            .Describe("Multiplier on the share of a chain anchor's (head / hips) motion that turns into swing")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimatorRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimatorRuntimeComponent>(
            "Carried animation state (runtime only): state machine, transition pose, root "
            "motion"
        )
            .Field("ActionStateName", &AnimatorRuntimeComponent::ActionStateName)
            .Field("TargetState", &AnimatorRuntimeComponent::TargetState)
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
            .Field("ActiveState", &AnimatorRuntimeComponent::ActiveState)
            .Field("ActiveCustomStateName", &AnimatorRuntimeComponent::ActiveCustomStateName)
            .Field("StateLocalTimeSec", &AnimatorRuntimeComponent::StateLocalTimeSec)
            .Field("StateMovingClip", &AnimatorRuntimeComponent::StateMovingClip)
            .Field("ActiveUpperBodyAction", &AnimatorRuntimeComponent::ActiveUpperBodyAction)
            .Field("RagdollDriven", &AnimatorRuntimeComponent::RagdollDriven)
            .Field("TeleportSerial", &AnimatorRuntimeComponent::TeleportSerial)
            .Field("PendingInertialization", &AnimatorRuntimeComponent::PendingInertialization)
            .Field("OnlySeenSmall", &AnimatorRuntimeComponent::OnlySeenSmall)
            .Field("AccumulatedThrottleSec", &AnimatorRuntimeComponent::AccumulatedThrottleSec)
            .Build();
    return Description;
}

const core::TypeDescriptor& SpringBoneRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SpringBoneRuntimeComponent>(
            "SpringBone swing carried from tick to tick (runtime only, "
            "stepped by anim.spring_bone)"
        )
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
            "What the animation shows this tick (runtime only): skinning matrices, morph "
            "weights, avatar"
        )
            .Field("ShowsLeaderPose", &SkinnedMeshRuntimeComponent::ShowsLeaderPose)
            .Field("LooksSmall", &SkinnedMeshRuntimeComponent::LooksSmall)
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationCacheRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationCacheRuntimeComponent>(
            "What the animation keeps for one entity between ticks (runtime only): loaded clips, joint indices, rigs"
        )
            .Build();
    return Description;
}

void ResolveTargetState(
    const AnimatorComponent& Animator,
    const AnimationGraphPlayerComponent* GraphPlayer,
    LocomotionAnimationState Posture,
    AnimatorRuntimeComponent& Run
) {
    const bool OnGround =
        Posture == LocomotionAnimationState::Grounded || Posture == LocomotionAnimationState::CustomState;
    Run.ActionInAir = Run.ActionInAir && Posture == LocomotionAnimationState::Jumping;
    const bool PlaysAirAction = Run.ActionInAir && !Run.ActionStateName.IsEmpty();
    if (!OnGround && !PlaysAirAction) {
        Run.ActionStateName = {};
        Run.ActionRestart = false;
        Run.TargetState = Posture;
        Run.TargetCustomStateName = {};
    } else if (!Run.ActionStateName.IsEmpty()) {
        Run.TargetState = LocomotionAnimationState::CustomState;
        Run.TargetCustomStateName = Run.ActionStateName;
    } else if (GraphPlayer != nullptr && !GraphPlayer->CustomStateName.IsEmpty()) {
        Run.TargetState = LocomotionAnimationState::CustomState;
        Run.TargetCustomStateName = GraphPlayer->CustomStateName;
    } else {
        Run.TargetState = LocomotionAnimationState::Grounded;
        Run.TargetCustomStateName = {};
    }
    if (!Run.UpperBodyActionName.IsEmpty()) {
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
            "Plays a graph state once on Target (a roll, a hit reaction), then follows its OnFinish"
        )
            .Field("Target", &AnimationActionRequest::Target)
            .Describe("Entity with an Animator")
            .Field("StateName", &AnimationActionRequest::StateName)
            .Describe("Graph state name")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationUpperBodyActionRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationUpperBodyActionRequest>(
            "Plays an upper-body layer once on Target over its Animator's UpperBodyAction"
        )
            .Field("Target", &AnimationUpperBodyActionRequest::Target)
            .Describe("Entity with an Animator")
            .Field("ActionName", &AnimationUpperBodyActionRequest::ActionName)
            .Describe("Graph upper-body layer name or clip path")
            .Field("Weight", &AnimationUpperBodyActionRequest::Weight)
            .Describe("Layer weight")
            .Range(0.0, 1.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationExternalDriveRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationExternalDriveRequest>(
            "Plays ClipPath at TimeSec on Target for this tick instead of its Animator (an external clock)"
        )
            .Field("Target", &AnimationExternalDriveRequest::Target)
            .Describe("Driven entity")
            .Field("ClipPath", &AnimationExternalDriveRequest::ClipPath)
            .Describe("Clip asset path")
            .Field("TimeSec", &AnimationExternalDriveRequest::TimeSec)
            .Describe("Clip time")
            .Field("Cut", &AnimationExternalDriveRequest::Cut)
            .Describe("The time jumped (a seek)")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationRagdollPoseRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationRagdollPoseRequest>(
            "Limb world poses of an active ragdoll after this tick's physics step"
        )
            .Field("Target", &AnimationRagdollPoseRequest::Target)
            .Describe("Entity with a Ragdoll")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationNotifyMessage::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationNotifyMessage>("A clip notify that fired this tick")
            .Field("Source", &AnimationNotifyMessage::Source)
            .Describe("Animated entity")
            .Field("EventName", &AnimationNotifyMessage::EventName)
            .Describe("Notify name")
            .Field("NormalizedPhase", &AnimationNotifyMessage::NormalizedPhase)
            .Describe("Locomotion phase [0..1] when it fired")
            .Field("LocomotionSpeedMps", &AnimationNotifyMessage::LocomotionSpeedMps)
            .Describe("Planar speed when it fired")
            .Build();
    return Description;
}

}  // namespace plana::anim
