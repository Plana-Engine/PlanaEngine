#pragma once

#include <string>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::anim {

enum class AnimPlaybackMode : u8 {
    SingleClip = 0,
    LocomotionBlend = 1,
};

enum class LocomotionAnimState : u8 {
    Grounded = 0,
    Jumping = 1,
    SitDriving = 2,
};

struct SkeletalMeshComponent {
    std::string MeshAssetPath = "character_mannequin/mesh_0";
    std::string SkeletonAssetPath = "character_mannequin/skeleton";
    std::string MaterialOverridePath;
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    bool CastShadows = true;
    bool Visible = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimatorComponent {
    AnimPlaybackMode Mode = AnimPlaybackMode::LocomotionBlend;
    LocomotionAnimState LocomotionState = LocomotionAnimState::Grounded;

    std::string ClipAssetPath = "character_mannequin/anim_Idle";
    std::string IdleClipPath = "character_mannequin/anim_Idle";
    std::string WalkClipPath = "character_mannequin/anim_Walk";
    std::string RunClipPath = "character_mannequin/anim_Run";
    std::string JumpClipPath = "character_mannequin/anim_Jump";
    std::string DrivingClipPath = "character_mannequin/anim_SitDriving";

    f32 PlaybackSpeed = 1.0f;
    bool Looping = true;
    f32 CurrentTimeSeconds = 0.0f;
    f32 NormalizedPhase = 0.0f;

    f32 LocomotionSpeedMps = 0.0f;
    f32 WalkReferenceSpeedMps = 2.4f;
    f32 RunReferenceSpeedMps = 6.0f;
    f32 StateBlendDuration = 0.18f;

    bool EnableFootIk = false;
    core::Vec3 LeftFootTargetModel{0.0f, 0.0f, 0.0f};
    core::Vec3 RightFootTargetModel{0.0f, 0.0f, 0.0f};
    f32 FootIkWeight = 0.0f;

    bool Playing = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::anim
