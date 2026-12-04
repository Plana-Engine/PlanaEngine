#include "plana/anim/AnimationComponents.h"

#include <array>
#include <span>

#include "plana/anim/AnimationRuntimeComponent.h"

namespace plana::anim {

const core::TypeDescriptor& SkeletalMeshComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;

    static const core::TypeDescriptor Description =
        core::TypeBuilder<SkeletalMeshComponent>(
            "SkeletalMesh",
            "Cooked skinned mesh, humanoid avatar, and master-pose component"
        )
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

namespace {

[[nodiscard]] std::span<const core::EnumEntry> GetLocomotionStateEnumEntries() {
    static const std::array<core::EnumEntry, 6> StateOptions = {{
        {.Name = "Grounded", .Value = static_cast<i64>(LocomotionAnimationState::Grounded)},
        {.Name = "Jumping", .Value = static_cast<i64>(LocomotionAnimationState::Jumping)},
        {.Name = "CustomState", .Value = static_cast<i64>(LocomotionAnimationState::CustomState)},
        {.Name = "Ragdoll", .Value = static_cast<i64>(LocomotionAnimationState::Ragdoll)},
        {.Name = "GetUpFront", .Value = static_cast<i64>(LocomotionAnimationState::GetUpFront)},
        {.Name = "GetUpBack", .Value = static_cast<i64>(LocomotionAnimationState::GetUpBack)},
    }};
    return StateOptions;
}

}  // namespace

const core::TypeDescriptor& AnimatorComponent::DescribeType() {
    static const std::array<core::EnumEntry, 2> TransitionOptions = {{
        {.Name = "Inertialization", .Value = static_cast<i64>(AnimationTransitionMode::Inertialization)},
        {.Name = "Crossfade", .Value = static_cast<i64>(AnimationTransitionMode::Crossfade)},
    }};
    static const std::array<core::EnumEntry, 3> ModeOptions = {{
        {.Name = "SingleClip", .Value = static_cast<i64>(AnimationPlaybackMode::SingleClip)},
        {.Name = "LocomotionBlend", .Value = static_cast<i64>(AnimationPlaybackMode::LocomotionBlend)},
        {.Name = "AnimationGraph", .Value = static_cast<i64>(AnimationPlaybackMode::AnimationGraph)},
    }};

    const std::span<const core::EnumEntry> StateOptions = GetLocomotionStateEnumEntries();

    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;
    constexpr core::FieldFlags RuntimeTunable = core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable;
    constexpr core::FieldFlags ReplicatedRuntimeTunable = RuntimeTunable | core::FieldFlags::Replicated;

    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimatorComponent>(
            "Animator",
            "Skeletal clip playback, 2D blend space, upper-body layers, and root motion"
        )
            .EnumField(
                "Mode",
                &AnimatorComponent::Mode,
                ModeOptions,
                ReplicatedDefault,
                "SingleClip, LocomotionBlend, or declarative AnimationGraph evaluation mode"
            )
            .EnumField(
                "LocomotionState",
                &AnimatorComponent::LocomotionState,
                StateOptions,
                ReplicatedDefault,
                "Active state machine posture"
            )
            .Field(
                "AnimationGraphProfile",
                &AnimatorComponent::AnimationGraphProfile,
                core::FieldFlags::Default,
                "AnimationGraph profile key in humanoid_locomotion.animgraph.json"
            )
            .Field(
                "ClipAssetPath",
                &AnimatorComponent::ClipAssetPath,
                core::FieldFlags::Default,
                "Clip path when Mode == SingleClip"
            )
            .Field("IdleClipPath", &AnimatorComponent::IdleClipPath, core::FieldFlags::Default, "Idle clip path")
            .Field("WalkClipPath", &AnimatorComponent::WalkClipPath, core::FieldFlags::Default, "Walk clip path")
            .Field("RunClipPath", &AnimatorComponent::RunClipPath, core::FieldFlags::Default, "Run clip path")
            .Field(
                "JumpClipPath",
                &AnimatorComponent::JumpClipPath,
                core::FieldFlags::Default,
                "Airborne / jump clip path"
            )
            .Field(
                "CustomStateName",
                &AnimatorComponent::CustomStateName,
                core::FieldFlags::Default,
                "AnimationGraph state key evaluated when LocomotionState is CustomState"
            )
            .Field(
                "OverrideClipPath",
                &AnimatorComponent::OverrideClipPath,
                core::FieldFlags::Default,
                "Fallback clip path evaluated when LocomotionState is CustomState"
            )
            .Field(
                "PlaybackSpeed",
                &AnimatorComponent::PlaybackSpeed,
                core::FieldFlags::Default,
                "Animation playback rate multiplier"
            )
            .Field(
                "Looping",
                &AnimatorComponent::Looping,
                core::FieldFlags::Default,
                "Wrap clip playback at duration boundary"
            )
            .Field(
                "CurrentTimeSec",
                &AnimatorComponent::CurrentTimeSec,
                ReplicatedDefault,
                "Elapsed playback time in seconds"
            )
            .Field(
                "NormalizedPhase",
                &AnimatorComponent::NormalizedPhase,
                RuntimeTunable,
                "Phase-locked locomotion cycle progress [0..1]"
            )
            .Field(
                "LocomotionSpeedMps",
                &AnimatorComponent::LocomotionSpeedMps,
                ReplicatedDefault,
                "Planar character speed driving locomotion blend"
            )
            .Field(
                "LocalMoveVelocity",
                &AnimatorComponent::LocalMoveVelocity,
                ReplicatedRuntimeTunable,
                "Character-local horizontal velocity [RightMps, ForwardMps] for 2D BlendSpace"
            )
            .Field(
                "LocalMoveIntent",
                &AnimatorComponent::LocalMoveIntent,
                core::FieldFlags::Inspectable,
                "Character-local direction the character is asked to go (length 0 = no input)"
            )
            .Field(
                "WalkReferenceSpeedMps",
                &AnimatorComponent::WalkReferenceSpeedMps,
                core::FieldFlags::Default,
                "Planar speed where Walk weight reaches 1.0"
            )
            .Field(
                "RunReferenceSpeedMps",
                &AnimatorComponent::RunReferenceSpeedMps,
                core::FieldFlags::Default,
                "Planar speed where Run weight reaches 1.0"
            )
            .Field(
                "StateBlendDuration",
                &AnimatorComponent::StateBlendDuration,
                core::FieldFlags::Default,
                "Crossfade duration in seconds when LocomotionState changes (TransitionMode Crossfade)"
            )
            .EnumField(
                "TransitionMode",
                &AnimatorComponent::TransitionMode,
                TransitionOptions,
                core::FieldFlags::Default,
                "How a LocomotionState change blends: Inertialization (offset fade) or Crossfade (frozen snapshot)"
            )
            .Field(
                "TransitionHalfLifeSec",
                &AnimatorComponent::TransitionHalfLifeSec,
                core::FieldFlags::Default,
                "Inertialization: seconds for the offset to the old pose to halve"
            )
            .Field(
                "UpperBodyAction",
                &AnimatorComponent::UpperBodyAction,
                ReplicatedDefault,
                "Named upper-body masked/additive layer action"
            )
            .Field(
                "UpperBodyWeight",
                &AnimatorComponent::UpperBodyWeight,
                ReplicatedDefault,
                "Upper-body layer blend weight [0..1]"
            )
            .Field(
                "UpperBodyTimeSec",
                &AnimatorComponent::UpperBodyTimeSec,
                RuntimeTunable,
                "Elapsed playback time on upper-body layer"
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
            .Field(
                "ExternalDriveActive",
                &AnimatorComponent::ExternalDriveActive,
                core::FieldFlags::Inspectable,
                "Set by an external clock (timeline) for the next anim.step; consumed by it"
            )
            .Field(
                "ExternalDriveApplied",
                &AnimatorComponent::ExternalDriveApplied,
                core::FieldFlags::Inspectable,
                "The last advancing anim.step played the external drive (zero-dt refreshes keep it)"
            )
            .Field(
                "ExternalClipPath",
                &AnimatorComponent::ExternalClipPath,
                core::FieldFlags::Inspectable,
                "Clip the external clock plays (authored clip settings stay untouched)"
            )
            .Field(
                "ExternalTimeSec",
                &AnimatorComponent::ExternalTimeSec,
                core::FieldFlags::Inspectable,
                "Clip time the external clock sets"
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
            .Field(
                "RayDownMarginM",
                &FootPlacementComponent::RayDownMarginM,
                core::FieldFlags::Default,
                "Downward raycast reach below character root (meters)"
            )
            .Field(
                "SoleHeightM",
                &FootPlacementComponent::SoleHeightM,
                core::FieldFlags::Default,
                "Vertical ankle-to-sole thickness (meters)"
            )
            .Field(
                "MaxPelvisDropM",
                &FootPlacementComponent::MaxPelvisDropM,
                core::FieldFlags::Default,
                "Maximum downward pelvis compensation (meters)"
            )
            .Field(
                "MaxPelvisRaiseM",
                &FootPlacementComponent::MaxPelvisRaiseM,
                core::FieldFlags::Default,
                "Maximum upward pelvis compensation clamp (meters)"
            )
            .Field(
                "PelvisInterpSpeed",
                &FootPlacementComponent::PelvisInterpSpeed,
                core::FieldFlags::Default,
                "Exponential smoothing rate for pelvis height offset"
            )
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
            .Field(
                "StrideStartSpeedMps",
                &FootPlacementComponent::StrideStartSpeedMps,
                core::FieldFlags::Default,
                "Planar speed where stride IK weight reduction begins (m/s)"
            )
            .Field(
                "StrideSpeedRangeMps",
                &FootPlacementComponent::StrideSpeedRangeMps,
                core::FieldFlags::Default,
                "Speed span over which stride IK weight reduction ramps to 1.0 (m/s)"
            )
            .Field(
                "StrideWeightDrop",
                &FootPlacementComponent::StrideWeightDrop,
                core::FieldFlags::Default,
                "Amount of foot IK weight attenuated at full stride speed [0..1]"
            )
            .Field(
                "BlendOutSpeed",
                &FootPlacementComponent::BlendOutSpeed,
                core::FieldFlags::Default,
                "Blend-out rate when airborne or above max speed (1/s)"
            )
            .Field(
                "Active",
                &FootPlacementComponent::Active,
                core::FieldFlags::Inspectable,
                "Telemetry: foot IK targets are valid this tick"
            )
            .Field(
                "Weight",
                &FootPlacementComponent::Weight,
                core::FieldFlags::Inspectable,
                "Telemetry: 2-bone foot IK blend weight [0..1]"
            )
            .Field(
                "PelvisHeightOffsetM",
                &FootPlacementComponent::PelvisHeightOffsetM,
                core::FieldFlags::Inspectable,
                "Telemetry: vertical pelvis offset in meters for stair/slope foot reach"
            )
            .Field(
                "LeftFootTargetModel",
                &FootPlacementComponent::LeftFootTargetModel,
                core::FieldFlags::Inspectable,
                "Telemetry: left foot IK target in character model space"
            )
            .Field(
                "RightFootTargetModel",
                &FootPlacementComponent::RightFootTargetModel,
                core::FieldFlags::Inspectable,
                "Telemetry: right foot IK target in character model space"
            )
            .Field(
                "LeftFootNormalModel",
                &FootPlacementComponent::LeftFootNormalModel,
                core::FieldFlags::Inspectable,
                "Telemetry: raycast left foot ground normal in model space"
            )
            .Field(
                "RightFootNormalModel",
                &FootPlacementComponent::RightFootNormalModel,
                core::FieldFlags::Inspectable,
                "Telemetry: raycast right foot ground normal in model space"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& LookAtIkComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LookAtIkComponent>("LookAtIk", "Head / neck / chest look-at IK toward a world point")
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
            .Field(
                "BlinkDurationSec",
                &ExpressionComponent::BlinkDurationSec,
                core::FieldFlags::Default,
                "Duration of a single blink pulse (seconds)"
            )
            .Field(
                "BlinkTimerSec",
                &ExpressionComponent::BlinkTimerSec,
                core::FieldFlags::Inspectable,
                "Current deterministic auto-blink phase (seconds)"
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

const core::TypeDescriptor& AnimationRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<AnimationRuntimeComponent>(
            "AnimationRuntime",
            "Carried animation state (runtime only, added by anim.step): state machine, crossfade pose, root motion, "
            "SpringBone swing"
        )
            .MarkRuntimeOnly()
            .Field("StateInitialized", &AnimationRuntimeComponent::StateInitialized, TelemetryFlags)
            .EnumField(
                "ActiveState",
                &AnimationRuntimeComponent::ActiveState,
                GetLocomotionStateEnumEntries(),
                TelemetryFlags
            )
            .Field("ActiveCustomStateName", &AnimationRuntimeComponent::ActiveCustomStateName, TelemetryFlags)
            .Field("StateTransitionElapsed", &AnimationRuntimeComponent::StateTransitionElapsed, TelemetryFlags)
            .Field("StateLocalTimeSec", &AnimationRuntimeComponent::StateLocalTimeSec, TelemetryFlags)
            .Field("StateMovingClip", &AnimationRuntimeComponent::StateMovingClip, TelemetryFlags)
            .Field("ActiveUpperBodyAction", &AnimationRuntimeComponent::ActiveUpperBodyAction, TelemetryFlags)
            .Field("RagdollDriven", &AnimationRuntimeComponent::RagdollDriven, TelemetryFlags)
            .Field("PendingInertialization", &AnimationRuntimeComponent::PendingInertialization, TelemetryFlags)
            .Field("AccumulatedThrottleSec", &AnimationRuntimeComponent::AccumulatedThrottleSec, TelemetryFlags)
            .Build();
    return Description;
}

}  // namespace plana::anim
