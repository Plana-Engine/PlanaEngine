#include "plana/anim/AnimationComponents.h"

#include <array>
#include <span>

#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/anim/SkeletalMeshRuntimeComponent.h"
#include "plana/anim/SpringBoneRuntimeComponent.h"

namespace plana::anim {

const core::TypeDescriptor& SkeletalMeshComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;

    static const core::TypeDescriptor Description =
        core::TypeBuilder<SkeletalMeshComponent>(
            "SkeletalMesh",
            "Cooked skinned mesh, humanoid avatar, and master-pose component"
        )
            .Requires<world::TransformComponent>()
            .Field(
                "MeshAssetPath",
                &SkeletalMeshComponent::MeshAssetPath,
                ReplicatedDefault,
                "Logical cooked skinned mesh or multi-node model path"
            )
            .Field(
                "SkeletonAssetPath",
                &SkeletalMeshComponent::SkeletonAssetPath,
                ReplicatedDefault,
                "Logical cooked skeleton path"
            )
            .Field(
                "AvatarAssetPath",
                &SkeletalMeshComponent::AvatarAssetPath,
                core::FieldFlags::Default,
                "Optional .avatar.json path (auto-resolved from skeleton if empty)"
            )
            .Field(
                "MaterialOverridePath",
                &SkeletalMeshComponent::MaterialOverridePath,
                core::FieldFlags::Default,
                "Optional material override path"
            )
            .Field(
                "MasterPose",
                &SkeletalMeshComponent::MasterPose,
                ReplicatedDefault,
                "Optional master entity (Uuid) whose bone palette this part shares (zero copy)"
            )
            .Field(
                "TintColor",
                &SkeletalMeshComponent::TintColor,
                core::FieldFlags::Default,
                "Linear RGBA albedo tint [r, g, b, a]"
            )
            .Field("UvScale", &SkeletalMeshComponent::UvScale, core::FieldFlags::Default, "UV tiling scale [u, v]")
            .Field(
                "CastShadows",
                &SkeletalMeshComponent::CastShadows,
                core::FieldFlags::Default,
                "Include skinned mesh in CSM shadow passes"
            )
            .Field(
                "Visible",
                &SkeletalMeshComponent::Visible,
                ReplicatedDefault,
                "Whether this skinned mesh is rendered"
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
            .Requires<SkeletalMeshComponent>()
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
                                                        .Requires<SkeletalMeshComponent, AnimatorComponent>()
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
            "The Animator plays an animation graph profile (locomotion blend space or motion matching, states, actions)"
        )
            .Requires<SkeletalMeshComponent, AnimatorComponent>()
            .ConflictsWith<AnimationClipPlayerComponent>()
            .Field(
                "Profile",
                &AnimationGraphPlayerComponent::Profile,
                core::FieldFlags::Default | core::FieldFlags::Replicated,
                "AnimationGraph profile key in animation_graph.json"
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
                "Clip played for CustomStateName when the graph profile has no state of that name"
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
            .Requires<SkeletalMeshComponent, AnimatorComponent>()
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

const core::TypeDescriptor& LookAtIkComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LookAtIkComponent>("LookAtIk", "Head / neck / chest look-at IK toward a world point")
            .Requires<SkeletalMeshComponent, AnimatorComponent>()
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
            .Requires<SkeletalMeshComponent, AnimatorComponent>()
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
            .Requires<SkeletalMeshComponent>()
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

const core::TypeDescriptor& SocketAttachmentComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SocketAttachmentComponent>(
            "SocketAttachment",
            "Binds entity Transform to a named Bone Socket on a humanoid"
        )
            .Requires<world::TransformComponent>()
            .MarkRootOnly()
            .Field(
                "Enabled",
                &SocketAttachmentComponent::Enabled,
                core::FieldFlags::Default,
                "Enable bone socket attachment sync"
            )
            .Field(
                "Target",
                &SocketAttachmentComponent::Target,
                core::FieldFlags::Default,
                "Uuid of the humanoid entity whose bone socket this entity follows"
            )
            .Field(
                "SocketName",
                &SocketAttachmentComponent::SocketName,
                core::FieldFlags::Default,
                "Bone socket name (e.g. RightHandSocket, LeftHandSocket, BackSocket, HeadSocket)"
            )
            .Field(
                "LocalOffset",
                &SocketAttachmentComponent::LocalOffset,
                core::FieldFlags::Default,
                "Additional local offset from socket"
            )
            .Field(
                "LocalRotation",
                &SocketAttachmentComponent::LocalRotation,
                core::FieldFlags::Default,
                "Additional local rotation [w, x, y, z]"
            )
            .Field(
                "LocalScale",
                &SocketAttachmentComponent::LocalScale,
                core::FieldFlags::Default,
                "Local attachment scale"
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
            .Requires<SkeletalMeshComponent>()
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
            .EnumField("LocomotionState", &AnimatorRuntimeComponent::LocomotionState, TelemetryFlags)
            .Field("ActionStateName", &AnimatorRuntimeComponent::ActionStateName, TelemetryFlags)
            .EnumField("TargetState", &AnimatorRuntimeComponent::TargetState, TelemetryFlags)
            .Field("TargetCustomStateName", &AnimatorRuntimeComponent::TargetCustomStateName, TelemetryFlags)
            .Field("UpperBodyActionName", &AnimatorRuntimeComponent::UpperBodyActionName, TelemetryFlags)
            .Field("UpperBodyActionWeight", &AnimatorRuntimeComponent::UpperBodyActionWeight, TelemetryFlags)
            .Field("TargetUpperBodyAction", &AnimatorRuntimeComponent::TargetUpperBodyAction, TelemetryFlags)
            .Field("TargetUpperBodyWeight", &AnimatorRuntimeComponent::TargetUpperBodyWeight, TelemetryFlags)
            .Field("CurrentTimeSec", &AnimatorRuntimeComponent::CurrentTimeSec, TelemetryFlags)
            .Field("NormalizedPhase", &AnimatorRuntimeComponent::NormalizedPhase, TelemetryFlags)
            .Field("UpperBodyTimeSec", &AnimatorRuntimeComponent::UpperBodyTimeSec, TelemetryFlags)
            .Field("LocomotionSpeedMps", &AnimatorRuntimeComponent::LocomotionSpeedMps, TelemetryFlags)
            .Field("LocalMoveVelocityMps", &AnimatorRuntimeComponent::LocalMoveVelocityMps, TelemetryFlags)
            .Field("LocalMoveInput", &AnimatorRuntimeComponent::LocalMoveInput, TelemetryFlags)
            .Field("Crouching", &AnimatorRuntimeComponent::Crouching, TelemetryFlags)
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

const core::TypeDescriptor& SkeletalMeshRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SkeletalMeshRuntimeComponent>(
            "SkeletalMeshRuntime",
            "What the animation shows this tick (runtime only, added by anim.prepare): skinning matrices, morph "
            "weights, avatar"
        )
            .MarkRuntimeOnly()
            .Field("UsesMasterPose", &SkeletalMeshRuntimeComponent::UsesMasterPose, core::FieldFlags::Inspectable)
            .Build();
    return Description;
}

world::EntityId FindPoseOwner(const world::World& World, world::EntityId Entity) noexcept {
    const auto* Shown = World.TryGet<SkeletalMeshRuntimeComponent>(Entity);
    const auto* Mesh = World.TryGet<SkeletalMeshComponent>(Entity);
    if (Shown == nullptr || Mesh == nullptr || !Shown->UsesMasterPose) {
        return Entity;
    }
    const world::EntityId Master = World.Resolve(Mesh->MasterPose);
    return Master.IsValid() ? Master : Entity;
}

namespace {

[[nodiscard]] const SkeletalMeshRuntimeComponent* FindShownPose(
    const world::World& World,
    world::EntityId Entity
) noexcept {
    return World.TryGet<SkeletalMeshRuntimeComponent>(FindPoseOwner(World, Entity));
}

}  // namespace

std::span<const core::Mat4> FindSkinningPalette(const world::World& World, world::EntityId Entity) noexcept {
    const SkeletalMeshRuntimeComponent* Shown = FindShownPose(World, Entity);
    return Shown != nullptr ? std::span<const core::Mat4>(Shown->SkinningMatrices) : std::span<const core::Mat4>{};
}

std::span<const core::Mat4> FindModelSpaceMatrices(const world::World& World, world::EntityId Entity) noexcept {
    const SkeletalMeshRuntimeComponent* Shown = FindShownPose(World, Entity);
    return Shown != nullptr ? std::span<const core::Mat4>(Shown->ModelSpaceMatrices) : std::span<const core::Mat4>{};
}

const asset::HumanoidAvatarData* FindEntityAvatar(const world::World& World, world::EntityId Entity) noexcept {
    const SkeletalMeshRuntimeComponent* Shown = FindShownPose(World, Entity);
    return Shown != nullptr ? Shown->Avatar.get() : nullptr;
}

std::span<const ActiveMorphWeightEntry> FindActiveMorphWeights(
    const world::World& World,
    world::EntityId Entity
) noexcept {
    const SkeletalMeshRuntimeComponent* Shown = FindShownPose(World, Entity);
    return Shown != nullptr ? std::span<const ActiveMorphWeightEntry>(Shown->MorphWeights)
                            : std::span<const ActiveMorphWeightEntry>{};
}

std::span<const ActiveMorphWeightEntry> FindPreviousMorphWeights(
    const world::World& World,
    world::EntityId Entity
) noexcept {
    const SkeletalMeshRuntimeComponent* Shown = FindShownPose(World, Entity);
    return Shown != nullptr ? std::span<const ActiveMorphWeightEntry>(Shown->PreviousMorphWeights)
                            : std::span<const ActiveMorphWeightEntry>{};
}

void ResolveTargetState(
    const AnimatorComponent& Animator,
    const AnimationGraphPlayerComponent* GraphPlayer,
    AnimatorRuntimeComponent& Run
) {
    if (Run.LocomotionState != LocomotionAnimationState::Grounded &&
        Run.LocomotionState != LocomotionAnimationState::CustomState) {
        Run.ActionStateName.clear();
        Run.ActionRestart = false;
        Run.TargetState = Run.LocomotionState;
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

const core::TypeDescriptor& AnimationPostureRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationPostureRequest>(
            "AnimationPostureRequest",
            "Body posture this tick as physics decides it (ragdoll, getting up, airborne)"
        )
            .Field("Target", &AnimationPostureRequest::Target, core::FieldFlags::Default, "Entity with an Animator")
            .EnumField("Posture", &AnimationPostureRequest::Posture, core::FieldFlags::Default, "Posture")
            .Build();
    return Description;
}

const core::TypeDescriptor& AnimationMovementRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationMovementRequest>(
            "AnimationMovementRequest",
            "Character movement this tick in the entity's local frame"
        )
            .Field("Target", &AnimationMovementRequest::Target, core::FieldFlags::Default, "Entity with an Animator")
            .Field(
                "LocalMoveVelocityMps",
                &AnimationMovementRequest::LocalMoveVelocityMps,
                core::FieldFlags::Default,
                "Local velocity (x right, y forward)"
            )
            .Field(
                "LocomotionSpeedMps",
                &AnimationMovementRequest::LocomotionSpeedMps,
                core::FieldFlags::Default,
                "Ground speed"
            )
            .Field(
                "LocalMoveInput",
                &AnimationMovementRequest::LocalMoveInput,
                core::FieldFlags::Default,
                "Local move input"
            )
            .Field("Crouching", &AnimationMovementRequest::Crouching, core::FieldFlags::Default, "The mover crouches")
            .Build();
    return Description;
}

}  // namespace plana::anim
