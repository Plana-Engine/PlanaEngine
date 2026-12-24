#include "plana/gameplay/CameraRig.h"
#include "plana/world/World.h"

namespace plana::gameplay {

const core::TypeDescriptor& ThirdPersonCameraComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ThirdPersonCameraComponent>(
            "3rd-person spring-arm orbit camera controller with wall avoidance."
        )
            .Requires<world::CameraComponent, world::TransformComponent>()
            .MarkRootOnly()
            .Field("Enabled", &ThirdPersonCameraComponent::Enabled)
            .Field("FollowPlayerSlot", &ThirdPersonCameraComponent::FollowPlayerSlot)
            .Describe("Player slot whose controlled character the camera follows while Target is unset")
            .Field("Target", &ThirdPersonCameraComponent::Target)
            .Describe("Uuid of an entity to follow instead of the player's character (cutscene, spectating)")
            .Field("PivotOverride", &ThirdPersonCameraComponent::PivotOverride)
            .ReadOnlyNotSaved()
            .Describe(
                "Entity game logic points the camera at instead of the target (e.g. a moving platform the player "
                "rides); "
                "unset = the target"
            )
            .Field("StartYawDeg", &ThirdPersonCameraComponent::StartYawDeg)
            .Field("StartPitchDeg", &ThirdPersonCameraComponent::StartPitchDeg)
            .Field("ArmLengthM", &ThirdPersonCameraComponent::ArmLengthM)
            .AtLeast(0.2)
            .Field("PivotOffsetM", &ThirdPersonCameraComponent::PivotOffsetM)
            .Field("ShoulderOffsetM", &ThirdPersonCameraComponent::ShoulderOffsetM)
            .Field("ProbeSphereRadiusM", &ThirdPersonCameraComponent::ProbeSphereRadiusM)
            .AtLeast(0.02)
            .Field("MinWallClearanceDistanceM", &ThirdPersonCameraComponent::MinWallClearanceDistanceM)
            .AtLeast(0.05)
            .Field("CollisionRecoverRatePerSec", &ThirdPersonCameraComponent::CollisionRecoverRatePerSec)
            .AtLeast(0.0)
            .Field("PitchMinDeg", &ThirdPersonCameraComponent::PitchMinDeg)
            .Range(-90.0, 0.0)
            .Field("PitchMaxDeg", &ThirdPersonCameraComponent::PitchMaxDeg)
            .Range(0.0, 90.0)
            .Field("LookSensitivityDegPerUnit", &ThirdPersonCameraComponent::LookSensitivityDegPerUnit)
            .AtLeast(0.0)
            .Field("FovDeg", &ThirdPersonCameraComponent::FovDeg)
            .Range(20.0, 130.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ThirdPersonCameraRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ThirdPersonCameraRuntimeComponent>(
            "Look direction and spring-arm length the camera rig computed (runtime only)"
        )
            .Field("OrbitYawDeg", &ThirdPersonCameraRuntimeComponent::OrbitYawDeg)
            .Field("OrbitPitchDeg", &ThirdPersonCameraRuntimeComponent::OrbitPitchDeg)
            .Field("CurrentArmLengthM", &ThirdPersonCameraRuntimeComponent::CurrentArmLengthM)
            .Field("WallOccluded", &ThirdPersonCameraRuntimeComponent::WallOccluded)
            .Field("Followed", &ThirdPersonCameraRuntimeComponent::Followed)
            .Field("HasStarted", &ThirdPersonCameraRuntimeComponent::HasStarted)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& FirstPersonCameraComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FirstPersonCameraComponent>(
            "First-person camera at the target character's eyes, turned by the look input."
        )
            .Requires<world::CameraComponent, world::TransformComponent>()
            .MarkRootOnly()
            .Field("Enabled", &FirstPersonCameraComponent::Enabled)
            .Field("FollowPlayerSlot", &FirstPersonCameraComponent::FollowPlayerSlot)
            .Describe("Player slot whose controlled character the camera rides on while Target is unset")
            .Field("Target", &FirstPersonCameraComponent::Target)
            .Describe("Uuid of a character to ride on instead of the player's character (cutscene, spectating)")
            .Field("EyeOffsetM", &FirstPersonCameraComponent::EyeOffsetM)
            .Field("StartYawDeg", &FirstPersonCameraComponent::StartYawDeg)
            .Field("StartPitchDeg", &FirstPersonCameraComponent::StartPitchDeg)
            .Field("PitchMinDeg", &FirstPersonCameraComponent::PitchMinDeg)
            .Range(-90.0, 0.0)
            .Field("PitchMaxDeg", &FirstPersonCameraComponent::PitchMaxDeg)
            .Range(0.0, 90.0)
            .Field("LookSensitivityDegPerUnit", &FirstPersonCameraComponent::LookSensitivityDegPerUnit)
            .AtLeast(0.0)
            .Field("FovDeg", &FirstPersonCameraComponent::FovDeg)
            .Range(20.0, 130.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& FirstPersonCameraRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FirstPersonCameraRuntimeComponent>(
            "Look direction the first-person rig computed (runtime only)"
        )
            .Field("YawDeg", &FirstPersonCameraRuntimeComponent::YawDeg)
            .Field("PitchDeg", &FirstPersonCameraRuntimeComponent::PitchDeg)
            .Field("Followed", &FirstPersonCameraRuntimeComponent::Followed)
            .Field("HasStarted", &FirstPersonCameraRuntimeComponent::HasStarted)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& FixedAngleCameraComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FixedAngleCameraComponent>(
            "Camera that follows the target character at one fixed angle and distance (top, side or quarter view); "
            "the look input does not turn it."
        )
            .Requires<world::CameraComponent, world::TransformComponent>()
            .MarkRootOnly()
            .Field("Enabled", &FixedAngleCameraComponent::Enabled)
            .Field("FollowPlayerSlot", &FixedAngleCameraComponent::FollowPlayerSlot)
            .Describe("Player slot whose controlled character the camera follows while Target is unset")
            .Field("Target", &FixedAngleCameraComponent::Target)
            .Describe("Uuid of an entity to follow instead of the player's character (cutscene, spectating)")
            .Field("YawDeg", &FixedAngleCameraComponent::YawDeg)
            .Describe("Turn around the up axis; 0 looks along -Z, and the player walks up the screen along it")
            .Field("PitchDeg", &FixedAngleCameraComponent::PitchDeg)
            .Describe("Tilt as in a Transform rotation (positive looks up): -90 = top view, 0 = side view")
            .Range(-90.0, 90.0)
            .Field("DistanceM", &FixedAngleCameraComponent::DistanceM)
            .Describe("Distance from the pivot back along the view")
            .AtLeast(0.1)
            .Field("PivotOffsetM", &FixedAngleCameraComponent::PivotOffsetM)
            .Describe("Point above the target the camera looks at")
            .Field("FovDeg", &FixedAngleCameraComponent::FovDeg)
            .Describe("Vertical field of view of a perspective Projection")
            .Range(20.0, 130.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CameraAimRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CameraAimRequest>("Turns a camera rig to look along a yaw and pitch")
            .Field("Camera", &CameraAimRequest::Camera)
            .Describe("Uuid of the camera rig entity")
            .Field("YawDeg", &CameraAimRequest::YawDeg)
            .Field("PitchDeg", &CameraAimRequest::PitchDeg)
            .Describe("Tilt as in a Transform rotation: positive looks up")
            .Build();
    return Descriptor;
}

void RegisterCameraRigComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<ThirdPersonCameraComponent>();
    TargetWorld.RegisterComponent<ThirdPersonCameraRuntimeComponent>();
    TargetWorld.RegisterComponent<FirstPersonCameraComponent>();
    TargetWorld.RegisterComponent<FirstPersonCameraRuntimeComponent>();
    TargetWorld.RegisterComponent<FixedAngleCameraComponent>();
    TargetWorld.RegisterRequest<CameraAimRequest>();
}

}  // namespace plana::gameplay
