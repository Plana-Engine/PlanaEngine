#include "plana/anim/AnimComponents.h"

#include <array>

namespace plana::anim {

const core::TypeDescriptor& SkeletalMeshComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;

    static const core::TypeDescriptor Desc =
        core::TypeBuilder<SkeletalMeshComponent>("SkeletalMesh", "Cooked skinned mesh and skeleton renderer component")
            .Field(
                "mesh_asset_path",
                "MeshAssetPath",
                &SkeletalMeshComponent::MeshAssetPath,
                ReplicatedDefault,
                "Logical cooked skinned mesh path"
            )
            .Field(
                "skeleton_asset_path",
                "SkeletonAssetPath",
                &SkeletalMeshComponent::SkeletonAssetPath,
                ReplicatedDefault,
                "Logical cooked skeleton path"
            )
            .Field(
                "material_override_path",
                "MaterialOverridePath",
                &SkeletalMeshComponent::MaterialOverridePath,
                core::FieldFlags::Default,
                "Optional material override path"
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

const core::TypeDescriptor& AnimatorComponent::DescribeType() {
    static const std::array<core::EnumEntry, 2> ModeOptions = {{
        {.Name = "SingleClip", .Value = static_cast<i64>(AnimPlaybackMode::SingleClip)},
        {.Name = "LocomotionBlend", .Value = static_cast<i64>(AnimPlaybackMode::LocomotionBlend)},
    }};

    static const std::array<core::EnumEntry, 3> StateOptions = {{
        {.Name = "Grounded", .Value = static_cast<i64>(LocomotionAnimState::Grounded)},
        {.Name = "Jumping", .Value = static_cast<i64>(LocomotionAnimState::Jumping)},
        {.Name = "SitDriving", .Value = static_cast<i64>(LocomotionAnimState::SitDriving)},
    }};

    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;

    static const core::TypeDescriptor Desc = core::TypeBuilder<AnimatorComponent>(
                                                 "Animator",
                                                 "Skeletal clip playback, 1D locomotion blend tree, and 2-bone IK state"
    )
                                                 .EnumField(
                                                     "mode",
                                                     "Mode",
                                                     &AnimatorComponent::Mode,
                                                     ModeOptions,
                                                     ReplicatedDefault,
                                                     "SingleClip or LocomotionBlend evaluation mode"
                                                 )
                                                 .EnumField(
                                                     "locomotion_state",
                                                     "LocomotionState",
                                                     &AnimatorComponent::LocomotionState,
                                                     StateOptions,
                                                     ReplicatedDefault,
                                                     "Active state machine posture (Grounded, Jumping, SitDriving)"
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
                                                     "driving_clip_path",
                                                     "DrivingClipPath",
                                                     &AnimatorComponent::DrivingClipPath,
                                                     core::FieldFlags::Default,
                                                     "Seated vehicle driving clip path"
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
                                                     "locomotion_speed_mps",
                                                     "LocomotionSpeedMps",
                                                     &AnimatorComponent::LocomotionSpeedMps,
                                                     ReplicatedDefault,
                                                     "Planar character speed driving Idle-Walk-Run blend"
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
                                                     "enable_foot_ik",
                                                     "EnableFootIk",
                                                     &AnimatorComponent::EnableFootIk,
                                                     core::FieldFlags::Default,
                                                     "Enable analytic 2-bone foot IK"
                                                 )
                                                 .Field(
                                                     "left_foot_target_model",
                                                     "LeftFootTargetModel",
                                                     &AnimatorComponent::LeftFootTargetModel,
                                                     core::FieldFlags::Default,
                                                     "Left foot IK target in character model space"
                                                 )
                                                 .Field(
                                                     "right_foot_target_model",
                                                     "RightFootTargetModel",
                                                     &AnimatorComponent::RightFootTargetModel,
                                                     core::FieldFlags::Default,
                                                     "Right foot IK target in character model space"
                                                 )
                                                 .Field(
                                                     "foot_ik_weight",
                                                     "FootIkWeight",
                                                     &AnimatorComponent::FootIkWeight,
                                                     core::FieldFlags::Default,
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

}  // namespace plana::anim
