#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "plana/anim/AnimationTypes.h"
#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/GroundMotion.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"

namespace plana::gameplay {
struct GameplayWriteKey;
}  // namespace plana::gameplay

namespace plana::anim {

enum class LocomotionAnimationState : u8 {
    Grounded = 0,
    Jumping = 1,
    CustomState = 2,
    Ragdoll = 3,
    GetUpFront = 4,
    GetUpBack = 5,
};

struct SkinnedMeshComponent {
    core::SkeletonPath SkeletonAssetPath;
    core::AvatarPath AvatarAssetPath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LeaderPoseComponent {
    world::EntityRef Leader{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimatorComponent {
    f32 PlaybackSpeedScale = 1.0f;
    f32 StartTimeSec = 0.0f;

    f32 TransitionHalfLifeSec = 0.05f;

    core::StringId UpperBodyAction;
    f32 UpperBodyWeight = 0.0f;

    bool EnableRootMotion = false;

    bool Playing = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationClipPlayerComponent {
    core::AnimationClipPath ClipAssetPath;
    bool Looping = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationGraphPlayerComponent {
    core::AnimationGraphPath Graph;
    core::StringId CustomStateName;
    core::AnimationClipPath OverrideClipPath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationActionRequest {
    world::EntityRef Target{};
    core::StringId StateName;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationUpperBodyActionRequest {
    world::EntityRef Target{};
    core::StringId ActionName;
    f32 Weight = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationExternalDriveRequest {
    world::EntityRef Target{};
    core::AnimationClipPath ClipPath;
    f32 TimeSec = 0.0f;
    bool Cut = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct AnimationRagdollPoseRequest {
    world::EntityRef Target{};
    std::vector<RagdollLimbWorldPose> Limbs;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FootPlacementComponent {
    bool Enabled = true;
    f32 RayUpMarginM = 0.48f;
    f32 RayDownMarginM = 0.55f;
    f32 SoleHeightM = 0.045f;
    f32 MaxPelvisDropM = 0.38f;
    f32 MaxPelvisRaiseM = 0.25f;
    f32 PelvisInterpPerSec = 14.0f;
    core::Degrees KneeSwivelAngleDeg{4.0f};
    f32 MaxSpeedMps = 7.5f;
    f32 BlendOutPerSec = 10.0f;

    f32 GroundHalfLifeSec = 0.04f;
    f32 SlopeHalfLifeSec = 0.01f;
    f32 MaxSlopeProbeSpeedMps = 3.6f;
    f32 StraightLegRatio = 0.975f;
    f32 PelvisDropMarginM = 0.17f;
    f32 PelvisHalfLifeSec = 0.06f;
    f32 PelvisRiseHalfLifeSec = 0.12f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FootPlacementRuntimeComponent {
    using WriteKey = gameplay::GameplayWriteKey;
    using RuntimeOf = FootPlacementComponent;

    bool Active = false;
    f32 Weight = 0.0f;
    f32 PelvisHeightOffsetM = 0.0f;
    core::Vec3 LeftFootTargetModelM{0.0f, 0.0f, 0.0f};
    core::Vec3 RightFootTargetModelM{0.0f, 0.0f, 0.0f};
    core::Vec3 LeftFootModelNormal = core::Axis::Up;
    core::Vec3 RightFootModelNormal = core::Axis::Up;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LocomotionInputRuntimeComponent {
    using WriteKey = gameplay::GameplayWriteKey;
    using RuntimeOf = AnimatorComponent;

    LocomotionAnimationState Posture = LocomotionAnimationState::Grounded;
    bool OnGround = true;
    f32 LocomotionSpeedMps = 0.0f;
    core::Vec2 LocalMoveVelocityXzMps{0.0f, 0.0f};
    core::Vec2 LocalMoveInput{0.0f, 0.0f};
    core::GroundMoveLimits LocalMoveLimits{};
    // How far moving ground, a lift or a platform, has carried the entity so far.
    core::DVec3 GroundTravelM{0.0, 0.0, 0.0};
    bool Crouching = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LookAtIkComponent {
    core::WorldPosition64 TargetWorld{0.0, 1.6, -5.0};
    f32 Weight = 0.0f;
    core::Degrees MaxYawDeg{75.0f};
    core::Degrees MaxPitchDeg{50.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct HandIkComponent {
    core::Vec3 LeftTargetModelM{-0.18f, 1.02f, -0.42f};
    core::Vec3 RightTargetModelM{0.18f, 1.02f, -0.42f};
    core::Vec3 LeftPoleModelDirection{-0.45f, -0.80f, 0.38f};
    core::Vec3 RightPoleModelDirection{0.45f, -0.80f, 0.38f};
    f32 Weight = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ExpressionComponent {
    f32 HappyWeight = 0.0f;
    f32 AngryWeight = 0.0f;
    f32 SadWeight = 0.0f;
    f32 RelaxedWeight = 0.0f;
    f32 SurprisedWeight = 0.0f;
    f32 BlinkWeight = 0.0f;
    f32 AaWeight = 0.0f;
    f32 IhWeight = 0.0f;
    f32 OuWeight = 0.0f;
    f32 EeWeight = 0.0f;
    f32 OhWeight = 0.0f;

    f32 PupilScale = 1.0f;
    f32 EyeCatchlightStrength = 1.0f;
    f32 EyeTrembleStrength = 0.0f;

    bool AutoBlinkEnabled = true;
    f32 BlinkIntervalSec = 3.8f;
    f32 BlinkDurationSec = 0.14f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SpringBoneComponent {
    bool Enabled = true;
    f32 WindScale = 1.0f;
    f32 Headwind = 0.0f;
    f32 StiffnessScale = 1.0f;
    f32 GravityScale = 1.0f;
    f32 DragScale = 1.0f;
    f32 AnchorInertiaScale = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CharacterModel {
    core::MeshPath Mesh;
    core::SkeletonPath Skeleton;
    core::AvatarPath Avatar;
};

// Every cooked humanoid model in order of its path; the engine keeps it up to date, also after an import.
struct CharacterModelsResource {
    static constexpr std::string_view ResourceName = "CharacterModels";

    std::vector<CharacterModel> Models;
    u64 AssetManifestRevision = 0;
};

}  // namespace plana::anim
