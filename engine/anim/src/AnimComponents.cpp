#include "plana/anim/AnimComponents.h"

#include <array>
#include <span>

#include "plana/anim/AnimRuntimeComponent.h"

namespace plana::anim {

const core::TypeDescriptor& SkeletalMeshComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;

    static const core::TypeDescriptor Desc = core::TypeBuilder<SkeletalMeshComponent>(
                                                 "SkeletalMesh",
                                                 "Cooked skinned mesh, humanoid avatar, and master-pose component"
    )
                                                 .Field(
                                                     "mesh_asset_path",
                                                     "MeshAssetPath",
                                                     &SkeletalMeshComponent::MeshAssetPath,
                                                     ReplicatedDefault,
                                                     "Logical cooked skinned mesh or multi-node model path"
                                                 )
                                                 .Field(
                                                     "skeleton_asset_path",
                                                     "SkeletonAssetPath",
                                                     &SkeletalMeshComponent::SkeletonAssetPath,
                                                     ReplicatedDefault,
                                                     "Logical cooked skeleton path"
                                                 )
                                                 .Field(
                                                     "avatar_asset_path",
                                                     "AvatarAssetPath",
                                                     &SkeletalMeshComponent::AvatarAssetPath,
                                                     core::FieldFlags::Default,
                                                     "Optional .avatar.json path (auto-resolved from skeleton if empty)"
                                                 )
                                                 .Field(
                                                     "material_override_path",
                                                     "MaterialOverridePath",
                                                     &SkeletalMeshComponent::MaterialOverridePath,
                                                     core::FieldFlags::Default,
                                                     "Optional material override path"
                                                 )
                                                 .Field(
                                                     "master_pose_entity_uuid",
                                                     "MasterPoseEntityUuid",
                                                     &SkeletalMeshComponent::MasterPoseEntityUuid,
                                                     ReplicatedDefault,
                                                     "Optional master entity UUID for Zero-Copy bone palette sharing"
                                                 )
                                                 .Field(
                                                     "tint_color",
                                                     "TintColor",
                                                     &SkeletalMeshComponent::TintColor,
                                                     core::FieldFlags::Default,
                                                     "Linear RGBA albedo tint [r, g, b, a]"
                                                 )
                                                 .Field(
                                                     "uv_scale",
                                                     "UvScale",
                                                     &SkeletalMeshComponent::UvScale,
                                                     core::FieldFlags::Default,
                                                     "UV tiling scale [u, v]"
                                                 )
                                                 .Field(
                                                     "cast_shadows",
                                                     "CastShadows",
                                                     &SkeletalMeshComponent::CastShadows,
                                                     core::FieldFlags::Default,
                                                     "Include skinned mesh in CSM shadow passes"
                                                 )
                                                 .Field(
                                                     "visible",
                                                     "Visible",
                                                     &SkeletalMeshComponent::Visible,
                                                     ReplicatedDefault,
                                                     "Whether this skinned mesh is rendered"
                                                 )
                                                 .Build();
    return Desc;
}

namespace {

[[nodiscard]] std::span<const core::EnumEntry> GetLocomotionStateEnumEntries() {
    static const std::array<core::EnumEntry, 6> StateOptions = {{
        {.Name = "Grounded", .Value = static_cast<i64>(LocomotionAnimState::Grounded)},
        {.Name = "Jumping", .Value = static_cast<i64>(LocomotionAnimState::Jumping)},
        {.Name = "CustomState", .Value = static_cast<i64>(LocomotionAnimState::CustomState)},
        {.Name = "Ragdoll", .Value = static_cast<i64>(LocomotionAnimState::Ragdoll)},
        {.Name = "GetUpFront", .Value = static_cast<i64>(LocomotionAnimState::GetUpFront)},
        {.Name = "GetUpBack", .Value = static_cast<i64>(LocomotionAnimState::GetUpBack)},
    }};
    return StateOptions;
}

}  // namespace

const core::TypeDescriptor& AnimatorComponent::DescribeType() {
    static const std::array<core::EnumEntry, 3> ModeOptions = {{
        {.Name = "SingleClip", .Value = static_cast<i64>(AnimPlaybackMode::SingleClip)},
        {.Name = "LocomotionBlend", .Value = static_cast<i64>(AnimPlaybackMode::LocomotionBlend)},
        {.Name = "AnimGraph", .Value = static_cast<i64>(AnimPlaybackMode::AnimGraph)},
    }};

    const std::span<const core::EnumEntry> StateOptions = GetLocomotionStateEnumEntries();

    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;
    constexpr core::FieldFlags RuntimeTunable = core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable;
    constexpr core::FieldFlags ReplicatedRuntimeTunable = RuntimeTunable | core::FieldFlags::Replicated;

    static const core::TypeDescriptor Desc =
        core::TypeBuilder<AnimatorComponent>(
            "Animator",
            "Skeletal clip playback, 2D blend space, upper-body layers, root motion, and IK state"
        )
            .EnumField(
                "mode",
                "Mode",
                &AnimatorComponent::Mode,
                ModeOptions,
                ReplicatedDefault,
                "SingleClip, LocomotionBlend, or declarative AnimGraph evaluation mode"
            )
            .EnumField(
                "locomotion_state",
                "LocomotionState",
                &AnimatorComponent::LocomotionState,
                StateOptions,
                ReplicatedDefault,
                "Active state machine posture"
            )
            .Field(
                "anim_graph_profile",
                "AnimGraphProfile",
                &AnimatorComponent::AnimGraphProfile,
                core::FieldFlags::Default,
                "AnimGraph profile key in humanoid_locomotion.animgraph.json"
            )
            .Field(
                "clip_asset_path",
                "ClipAssetPath",
                &AnimatorComponent::ClipAssetPath,
                core::FieldFlags::Default,
                "Clip path when Mode == SingleClip"
            )
            .Field(
                "idle_clip_path",
                "IdleClipPath",
                &AnimatorComponent::IdleClipPath,
                core::FieldFlags::Default,
                "Idle clip path"
            )
            .Field(
                "walk_clip_path",
                "WalkClipPath",
                &AnimatorComponent::WalkClipPath,
                core::FieldFlags::Default,
                "Walk clip path"
            )
            .Field(
                "run_clip_path",
                "RunClipPath",
                &AnimatorComponent::RunClipPath,
                core::FieldFlags::Default,
                "Run clip path"
            )
            .Field(
                "jump_clip_path",
                "JumpClipPath",
                &AnimatorComponent::JumpClipPath,
                core::FieldFlags::Default,
                "Airborne / jump clip path"
            )
            .Field(
                "custom_state_name",
                "CustomStateName",
                &AnimatorComponent::CustomStateName,
                core::FieldFlags::Default,
                "AnimGraph state key evaluated when LocomotionState is CustomState"
            )
            .Field(
                "override_clip_path",
                "OverrideClipPath",
                &AnimatorComponent::OverrideClipPath,
                core::FieldFlags::Default,
                "Fallback clip path evaluated when LocomotionState is CustomState"
            )
            .Field(
                "playback_speed",
                "PlaybackSpeed",
                &AnimatorComponent::PlaybackSpeed,
                core::FieldFlags::Default,
                "Animation playback rate multiplier"
            )
            .Field(
                "looping",
                "Looping",
                &AnimatorComponent::Looping,
                core::FieldFlags::Default,
                "Wrap clip playback at duration boundary"
            )
            .Field(
                "current_time_seconds",
                "CurrentTimeSeconds",
                &AnimatorComponent::CurrentTimeSeconds,
                ReplicatedDefault,
                "Elapsed playback time in seconds"
            )
            .Field(
                "normalized_phase",
                "NormalizedPhase",
                &AnimatorComponent::NormalizedPhase,
                RuntimeTunable,
                "Phase-locked locomotion cycle progress [0..1]"
            )
            .Field(
                "locomotion_speed_mps",
                "LocomotionSpeedMps",
                &AnimatorComponent::LocomotionSpeedMps,
                ReplicatedDefault,
                "Planar character speed driving locomotion blend"
            )
            .Field(
                "local_move_velocity",
                "LocalMoveVelocity",
                &AnimatorComponent::LocalMoveVelocity,
                ReplicatedRuntimeTunable,
                "Character-local horizontal velocity [RightMps, ForwardMps] for 2D BlendSpace"
            )
            .Field(
                "walk_reference_speed_mps",
                "WalkReferenceSpeedMps",
                &AnimatorComponent::WalkReferenceSpeedMps,
                core::FieldFlags::Default,
                "Planar speed where Walk weight reaches 1.0"
            )
            .Field(
                "run_reference_speed_mps",
                "RunReferenceSpeedMps",
                &AnimatorComponent::RunReferenceSpeedMps,
                core::FieldFlags::Default,
                "Planar speed where Run weight reaches 1.0"
            )
            .Field(
                "state_blend_duration",
                "StateBlendDuration",
                &AnimatorComponent::StateBlendDuration,
                core::FieldFlags::Default,
                "Crossfade duration in seconds when LocomotionState changes"
            )
            .Field(
                "upper_body_action",
                "UpperBodyAction",
                &AnimatorComponent::UpperBodyAction,
                ReplicatedDefault,
                "Named upper-body masked/additive layer action"
            )
            .Field(
                "upper_body_weight",
                "UpperBodyWeight",
                &AnimatorComponent::UpperBodyWeight,
                ReplicatedDefault,
                "Upper-body layer blend weight [0..1]"
            )
            .Field(
                "upper_body_time_seconds",
                "UpperBodyTimeSeconds",
                &AnimatorComponent::UpperBodyTimeSeconds,
                RuntimeTunable,
                "Elapsed playback time on upper-body layer"
            )
            .Field(
                "enable_root_motion",
                "EnableRootMotion",
                &AnimatorComponent::EnableRootMotion,
                core::FieldFlags::Default,
                "Extract horizontal root displacement from clip"
            )
            .Field(
                "enable_foot_ik",
                "EnableFootIk",
                &AnimatorComponent::EnableFootIk,
                core::FieldFlags::Inspectable,
                "Enable analytic 2-bone foot IK"
            )
            .Field(
                "left_foot_target_model",
                "LeftFootTargetModel",
                &AnimatorComponent::LeftFootTargetModel,
                core::FieldFlags::Inspectable,
                "Left foot IK target in character model space"
            )
            .Field(
                "right_foot_target_model",
                "RightFootTargetModel",
                &AnimatorComponent::RightFootTargetModel,
                core::FieldFlags::Inspectable,
                "Right foot IK target in character model space"
            )
            .Field(
                "left_foot_normal_model",
                "LeftFootNormalModel",
                &AnimatorComponent::LeftFootNormalModel,
                core::FieldFlags::Inspectable,
                "Raycast left foot ground normal in model space"
            )
            .Field(
                "right_foot_normal_model",
                "RightFootNormalModel",
                &AnimatorComponent::RightFootNormalModel,
                core::FieldFlags::Inspectable,
                "Raycast right foot ground normal in model space"
            )
            .Field(
                "pelvis_height_offset_m",
                "PelvisHeightOffsetM",
                &AnimatorComponent::PelvisHeightOffsetM,
                core::FieldFlags::Inspectable,
                "Vertical pelvis drop offset in meters for stair/slope foot reach"
            )
            .Field(
                "foot_ik_weight",
                "FootIkWeight",
                &AnimatorComponent::FootIkWeight,
                core::FieldFlags::Inspectable,
                "2-bone foot IK blend weight [0..1]"
            )
            .Field(
                "playing",
                "Playing",
                &AnimatorComponent::Playing,
                core::FieldFlags::Default,
                "Advance animation time on fixed ticks"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& HumanoidIkComponent::DescribeType() {
    constexpr core::FieldFlags RuntimeTunable = core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable;

    static const core::TypeDescriptor Desc =
        core::TypeBuilder<HumanoidIkComponent>(
            "HumanoidIk",
            "Physics-raycast Foot Placement, Look-At, and generic 2-Bone Hand IK"
        )
            .Field(
                "enable_foot_placement",
                "EnableFootPlacement",
                &HumanoidIkComponent::EnableFootPlacement,
                core::FieldFlags::Default,
                "Automatically raycast stairs/slopes for foot placement & pelvis offset"
            )
            .Field(
                "foot_ray_up_margin_m",
                "FootRayUpMarginM",
                &HumanoidIkComponent::FootRayUpMarginM,
                core::FieldFlags::Default,
                "Upward raycast start margin above animated ankle (meters)"
            )
            .Field(
                "foot_ray_down_margin_m",
                "FootRayDownMarginM",
                &HumanoidIkComponent::FootRayDownMarginM,
                core::FieldFlags::Default,
                "Downward raycast reach below character root (meters)"
            )
            .Field(
                "foot_sole_height_m",
                "FootSoleHeightM",
                &HumanoidIkComponent::FootSoleHeightM,
                core::FieldFlags::Default,
                "Vertical ankle-to-sole thickness (meters)"
            )
            .Field(
                "max_pelvis_drop_m",
                "MaxPelvisDropM",
                &HumanoidIkComponent::MaxPelvisDropM,
                core::FieldFlags::Default,
                "Maximum downward pelvis compensation (meters)"
            )
            .Field(
                "max_pelvis_raise_m",
                "MaxPelvisRaiseM",
                &HumanoidIkComponent::MaxPelvisRaiseM,
                core::FieldFlags::Default,
                "Maximum upward pelvis compensation clamp (meters)"
            )
            .Field(
                "pelvis_interp_speed",
                "PelvisInterpSpeed",
                &HumanoidIkComponent::PelvisInterpSpeed,
                core::FieldFlags::Default,
                "Exponential smoothing rate for pelvis height offset"
            )
            .Field(
                "knee_swivel_angle_deg",
                "KneeSwivelAngleDeg",
                &HumanoidIkComponent::KneeSwivelAngleDeg,
                core::FieldFlags::Default,
                "Outward knee pole-vector swivel bias (degrees)"
            )
            .Field(
                "foot_ik_max_speed_mps",
                "FootIkMaxSpeedMps",
                &HumanoidIkComponent::FootIkMaxSpeedMps,
                core::FieldFlags::Default,
                "Planar speed cutoff above which Foot Placement IK blends out (m/s)"
            )
            .Field(
                "foot_ik_stride_start_speed_mps",
                "FootIkStrideStartSpeedMps",
                &HumanoidIkComponent::FootIkStrideStartSpeedMps,
                core::FieldFlags::Default,
                "Planar speed where stride IK weight reduction begins (m/s)"
            )
            .Field(
                "foot_ik_stride_speed_range_mps",
                "FootIkStrideSpeedRangeMps",
                &HumanoidIkComponent::FootIkStrideSpeedRangeMps,
                core::FieldFlags::Default,
                "Speed span over which stride IK weight reduction ramps to 1.0 (m/s)"
            )
            .Field(
                "foot_ik_stride_weight_drop",
                "FootIkStrideWeightDrop",
                &HumanoidIkComponent::FootIkStrideWeightDrop,
                core::FieldFlags::Default,
                "Amount of Foot IK weight attenuated at full stride speed [0..1]"
            )
            .Field(
                "foot_ik_blend_out_speed",
                "FootIkBlendOutSpeed",
                &HumanoidIkComponent::FootIkBlendOutSpeed,
                core::FieldFlags::Default,
                "Blend-out rate when airborne or above max Foot IK speed (1/s)"
            )
            .Field(
                "enable_look_at",
                "EnableLookAt",
                &HumanoidIkComponent::EnableLookAt,
                core::FieldFlags::Default,
                "Enable head/neck/chest Look-At IK"
            )
            .Field(
                "look_at_target_world",
                "LookAtTargetWorld",
                &HumanoidIkComponent::LookAtTargetWorld,
                core::FieldFlags::Default,
                "WorldPos64 target point for Look-At IK"
            )
            .Field(
                "look_at_weight",
                "LookAtWeight",
                &HumanoidIkComponent::LookAtWeight,
                core::FieldFlags::Default,
                "Look-At IK blend weight [0..1]"
            )
            .Field(
                "look_at_max_yaw_deg",
                "LookAtMaxYawDeg",
                &HumanoidIkComponent::LookAtMaxYawDeg,
                core::FieldFlags::Default,
                "Maximum horizontal head Look-At cone angle (deg)"
            )
            .Field(
                "look_at_max_pitch_deg",
                "LookAtMaxPitchDeg",
                &HumanoidIkComponent::LookAtMaxPitchDeg,
                core::FieldFlags::Default,
                "Maximum vertical head Look-At cone angle (deg)"
            )
            .Field(
                "enable_hand_ik",
                "EnableHandIk",
                &HumanoidIkComponent::EnableHandIk,
                core::FieldFlags::Default,
                "Enable 2-bone left/right hand IK toward LeftHandTargetModel / RightHandTargetModel"
            )
            .Field(
                "left_hand_target_model",
                "LeftHandTargetModel",
                &HumanoidIkComponent::LeftHandTargetModel,
                RuntimeTunable,
                "Left hand 2-bone IK target in model space"
            )
            .Field(
                "right_hand_target_model",
                "RightHandTargetModel",
                &HumanoidIkComponent::RightHandTargetModel,
                RuntimeTunable,
                "Right hand 2-bone IK target in model space"
            )
            .Field(
                "left_hand_pole_model",
                "LeftHandPoleModel",
                &HumanoidIkComponent::LeftHandPoleModel,
                core::FieldFlags::Default,
                "Left elbow pole-vector hint direction in model space"
            )
            .Field(
                "right_hand_pole_model",
                "RightHandPoleModel",
                &HumanoidIkComponent::RightHandPoleModel,
                core::FieldFlags::Default,
                "Right elbow pole-vector hint direction in model space"
            )
            .Field(
                "hand_ik_weight",
                "HandIkWeight",
                &HumanoidIkComponent::HandIkWeight,
                RuntimeTunable,
                "Hand 2-bone IK blend weight [0..1]"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& ExpressionComponent::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<ExpressionComponent>(
            "Expression",
            "VRM / Humanoid facial morph target preset weights & auto-blink"
        )
            .Field(
                "happy",
                "Happy",
                &ExpressionComponent::Happy,
                core::FieldFlags::Default,
                "Happy / Smile expression weight [0..1]"
            )
            .Field(
                "angry",
                "Angry",
                &ExpressionComponent::Angry,
                core::FieldFlags::Default,
                "Angry expression weight [0..1]"
            )
            .Field("sad", "Sad", &ExpressionComponent::Sad, core::FieldFlags::Default, "Sad expression weight [0..1]")
            .Field(
                "relaxed",
                "Relaxed",
                &ExpressionComponent::Relaxed,
                core::FieldFlags::Default,
                "Relaxed expression weight [0..1]"
            )
            .Field(
                "surprised",
                "Surprised",
                &ExpressionComponent::Surprised,
                core::FieldFlags::Default,
                "Surprised expression weight [0..1]"
            )
            .Field(
                "blink",
                "Blink",
                &ExpressionComponent::Blink,
                core::FieldFlags::Default,
                "Manual eye blink weight [0..1]"
            )
            .Field(
                "aa",
                "Aa",
                &ExpressionComponent::Aa,
                core::FieldFlags::Default,
                "Vowel 'Aa' mouth opening weight [0..1]"
            )
            .Field("ih", "Ih", &ExpressionComponent::Ih, core::FieldFlags::Default, "Vowel 'Ih' lip-sync weight [0..1]")
            .Field("ou", "Ou", &ExpressionComponent::Ou, core::FieldFlags::Default, "Vowel 'Ou' lip-sync weight [0..1]")
            .Field("ee", "Ee", &ExpressionComponent::Ee, core::FieldFlags::Default, "Vowel 'Ee' lip-sync weight [0..1]")
            .Field("oh", "Oh", &ExpressionComponent::Oh, core::FieldFlags::Default, "Vowel 'Oh' lip-sync weight [0..1]")
            .Field(
                "auto_blink_enabled",
                "AutoBlinkEnabled",
                &ExpressionComponent::AutoBlinkEnabled,
                core::FieldFlags::Default,
                "Enable deterministic periodic eye blinking"
            )
            .Field(
                "blink_interval_sec",
                "BlinkIntervalSec",
                &ExpressionComponent::BlinkIntervalSec,
                core::FieldFlags::Default,
                "Seconds between automatic blinks"
            )
            .Field(
                "blink_duration_sec",
                "BlinkDurationSec",
                &ExpressionComponent::BlinkDurationSec,
                core::FieldFlags::Default,
                "Duration of a single blink pulse (seconds)"
            )
            .Field(
                "blink_timer_sec",
                "BlinkTimerSec",
                &ExpressionComponent::BlinkTimerSec,
                core::FieldFlags::Inspectable,
                "Current deterministic auto-blink phase (seconds)"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& ModularCharacterComponent::DescribeType() {
    static const core::TypeDescriptor Desc = core::TypeBuilder<ModularCharacterComponent>(
                                                 "ModularCharacter",
                                                 "Zero-Copy MasterPose modular character outfit part mesh slots"
    )
                                                 .Field(
                                                     "enabled",
                                                     "Enabled",
                                                     &ModularCharacterComponent::Enabled,
                                                     core::FieldFlags::Default,
                                                     "Render modular character part slots"
                                                 )
                                                 .Field(
                                                     "head_mesh_path",
                                                     "HeadMeshPath",
                                                     &ModularCharacterComponent::HeadMeshPath,
                                                     core::FieldFlags::Default,
                                                     "Cooked skinned mesh path for Head/Face slot"
                                                 )
                                                 .Field(
                                                     "hair_mesh_path",
                                                     "HairMeshPath",
                                                     &ModularCharacterComponent::HairMeshPath,
                                                     core::FieldFlags::Default,
                                                     "Cooked skinned mesh path for Hair/Headgear slot"
                                                 )
                                                 .Field(
                                                     "top_mesh_path",
                                                     "TopMeshPath",
                                                     &ModularCharacterComponent::TopMeshPath,
                                                     core::FieldFlags::Default,
                                                     "Cooked skinned mesh path for Upper-body/Jacket slot"
                                                 )
                                                 .Field(
                                                     "bottom_mesh_path",
                                                     "BottomMeshPath",
                                                     &ModularCharacterComponent::BottomMeshPath,
                                                     core::FieldFlags::Default,
                                                     "Cooked skinned mesh path for Lower-body/Pants slot"
                                                 )
                                                 .Field(
                                                     "shoes_mesh_path",
                                                     "ShoesMeshPath",
                                                     &ModularCharacterComponent::ShoesMeshPath,
                                                     core::FieldFlags::Default,
                                                     "Cooked skinned mesh path for Footwear slot"
                                                 )
                                                 .Field(
                                                     "accessory_mesh_path",
                                                     "AccessoryMeshPath",
                                                     &ModularCharacterComponent::AccessoryMeshPath,
                                                     core::FieldFlags::Default,
                                                     "Cooked skinned mesh path for Accessory/Backpack slot"
                                                 )
                                                 .Build();
    return Desc;
}

const core::TypeDescriptor& SocketAttachmentComponent::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<SocketAttachmentComponent>(
            "SocketAttachment",
            "Binds entity Transform to a named Bone Socket on a humanoid"
        )
            .Field(
                "enabled",
                "Enabled",
                &SocketAttachmentComponent::Enabled,
                core::FieldFlags::Default,
                "Enable bone socket attachment sync"
            )
            .Field(
                "target_entity_uuid",
                "TargetEntityUuid",
                &SocketAttachmentComponent::TargetEntityUuid,
                core::FieldFlags::Default,
                "UUID of the target humanoid entity"
            )
            .Field(
                "target_entity_name",
                "TargetEntityName",
                &SocketAttachmentComponent::TargetEntityName,
                core::FieldFlags::Default,
                "Fallback name of the target humanoid entity if UUID is unset"
            )
            .Field(
                "socket_name",
                "SocketName",
                &SocketAttachmentComponent::SocketName,
                core::FieldFlags::Default,
                "Bone socket name (e.g. RightHandSocket, LeftHandSocket, BackSocket, HeadSocket)"
            )
            .Field(
                "local_offset",
                "LocalOffset",
                &SocketAttachmentComponent::LocalOffset,
                core::FieldFlags::Default,
                "Additional local offset from socket"
            )
            .Field(
                "local_rotation",
                "LocalRotation",
                &SocketAttachmentComponent::LocalRotation,
                core::FieldFlags::Default,
                "Additional local rotation [w, x, y, z]"
            )
            .Field(
                "local_scale",
                "LocalScale",
                &SocketAttachmentComponent::LocalScale,
                core::FieldFlags::Default,
                "Local attachment scale"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& SpringBoneComponent::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<SpringBoneComponent>(
            "SpringBone",
            "Opt-in VRM SpringBone secondary physics (hair / cloth / accessories) multipliers"
        )
            .Field(
                "enabled",
                "Enabled",
                &SpringBoneComponent::Enabled,
                core::FieldFlags::Default,
                "Simulate the cooked avatar spring bone chains for this entity"
            )
            .Field(
                "wind_scale",
                "WindScale",
                &SpringBoneComponent::WindScale,
                core::FieldFlags::Default,
                "Multiplier on the global springbone wind field force"
            )
            .Field(
                "stiffness_scale",
                "StiffnessScale",
                &SpringBoneComponent::StiffnessScale,
                core::FieldFlags::Default,
                "Multiplier on per-joint stiffness toward the animated rest direction"
            )
            .Field(
                "gravity_scale",
                "GravityScale",
                &SpringBoneComponent::GravityScale,
                core::FieldFlags::Default,
                "Multiplier on per-joint gravity power"
            )
            .Field(
                "drag_scale",
                "DragScale",
                &SpringBoneComponent::DragScale,
                core::FieldFlags::Default,
                "Multiplier on per-joint drag force"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& AnimRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<AnimRuntimeComponent>(
            "AnimRuntime",
            "Carried animation state (runtime only, added by anim.step): state machine, crossfade pose, root motion, "
            "SpringBone swing"
        )
            .MarkRuntimeOnly()
            .Field("state_initialized", "StateInitialized", &AnimRuntimeComponent::StateInitialized, TelemetryFlags)
            .EnumField(
                "active_state",
                "ActiveState",
                &AnimRuntimeComponent::ActiveState,
                GetLocomotionStateEnumEntries(),
                TelemetryFlags
            )
            .Field(
                "active_custom_state_name",
                "ActiveCustomStateName",
                &AnimRuntimeComponent::ActiveCustomStateName,
                TelemetryFlags
            )
            .Field(
                "state_transition_elapsed",
                "StateTransitionElapsed",
                &AnimRuntimeComponent::StateTransitionElapsed,
                TelemetryFlags
            )
            .Field(
                "state_local_time_seconds",
                "StateLocalTimeSeconds",
                &AnimRuntimeComponent::StateLocalTimeSeconds,
                TelemetryFlags
            )
            .Field(
                "active_upper_body_action",
                "ActiveUpperBodyAction",
                &AnimRuntimeComponent::ActiveUpperBodyAction,
                TelemetryFlags
            )
            .Field("ragdoll_driven", "RagdollDriven", &AnimRuntimeComponent::RagdollDriven, TelemetryFlags)
            .Field(
                "accumulated_throttle_dt",
                "AccumulatedThrottleDt",
                &AnimRuntimeComponent::AccumulatedThrottleDt,
                TelemetryFlags
            )
            .Build();
    return Desc;
}

}  // namespace plana::anim
