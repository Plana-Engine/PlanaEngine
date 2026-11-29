#include "plana/world/Components.h"

#include <array>

namespace plana::world {

const core::TypeDescriptor& NameComponent::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<NameComponent>("Name", "Human/agent-readable entity name and tag")
            .Field("name", "Name", &NameComponent::Name,
                   core::FieldFlags::Default | core::FieldFlags::Replicated,
                   "Entity display or lookup name")
            .Field("tag", "Tag", &NameComponent::Tag,
                   core::FieldFlags::Default | core::FieldFlags::Replicated,
                   "Optional grouping/category tag")
            .Build();
    return Desc;
}

const core::TypeDescriptor& TransformComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault =
        core::FieldFlags::Default | core::FieldFlags::Replicated;
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<TransformComponent>(
            "Transform", "64-bit open-world position (WorldPos64), orientation, and scale")
            .Field("position", "Position", &TransformComponent::Position, ReplicatedDefault,
                   "WorldPos64 [x, y, z] coordinates in meters (float64)")
            .Field("rotation", "Rotation", &TransformComponent::Rotation, ReplicatedDefault,
                   "Unit quaternion [w, x, y, z]")
            .Field("scale", "Scale", &TransformComponent::Scale, ReplicatedDefault,
                   "Non-uniform scale [x, y, z]")
            .Field("parent_uuid", "ParentUuid", &TransformComponent::ParentUuid, ReplicatedDefault,
                   "Optional parent entity UUID for hierarchical transform sync")
            .Field("local_offset", "LocalOffset", &TransformComponent::LocalOffset,
                   ReplicatedDefault, "Local offset relative to parent when parent_uuid is valid")
            .Field("local_rotation", "LocalRotation", &TransformComponent::LocalRotation,
                   ReplicatedDefault, "Local rotation relative to parent when parent_uuid is valid")
            .Build();
    return Desc;
}

const core::TypeDescriptor& ProceduralMeshComponent::DescribeType() {
    static const std::array<core::EnumEntry, 3> ShapeOptions = {{
        {.Name = "Box", .Value = static_cast<i64>(PrimitiveShape::Box)},
        {.Name = "Sphere", .Value = static_cast<i64>(PrimitiveShape::Sphere)},
        {.Name = "Plane", .Value = static_cast<i64>(PrimitiveShape::Plane)},
    }};

    static const core::TypeDescriptor Desc =
        core::TypeBuilder<ProceduralMeshComponent>(
            "ProceduralMesh", "Procedural primitive mesh renderer (Box, Sphere, Plane)")
            .EnumField("shape", "Shape", &ProceduralMeshComponent::Shape, ShapeOptions,
                       core::FieldFlags::Default | core::FieldFlags::Replicated,
                       "Primitive geometry kind")
            .Field("tint_color", "TintColor", &ProceduralMeshComponent::TintColor,
                   core::FieldFlags::Default, "Linear RGBA albedo tint [r, g, b, a]")
            .Field("uv_scale", "UvScale", &ProceduralMeshComponent::UvScale,
                   core::FieldFlags::Default, "Texture UV tiling factor [u, v]")
            .Field("use_checker_texture", "UseCheckerTexture",
                   &ProceduralMeshComponent::UseCheckerTexture, core::FieldFlags::Default,
                   "Sample bindless checkerboard pattern")
            .Field("wireframe_debug", "WireframeDebug", &ProceduralMeshComponent::WireframeDebug,
                   core::FieldFlags::Default, "Emit bounding wireframe lines into DebugDrawBuffer")
            .Field("visible", "Visible", &ProceduralMeshComponent::Visible,
                   core::FieldFlags::Default | core::FieldFlags::Replicated,
                   "Whether this mesh is extracted into RenderScene")
            .Build();
    return Desc;
}

const core::TypeDescriptor& CameraComponent::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<CameraComponent>("Camera", "Perspective camera lens parameters")
            .Field("fov_y_degrees", "FovYDegrees", &CameraComponent::FovYDegrees,
                   core::FieldFlags::Default, "Vertical field of view in degrees")
            .Field("near_plane", "NearPlane", &CameraComponent::NearPlane,
                   core::FieldFlags::Default, "Near clip distance in meters")
            .Field("far_plane", "FarPlane", &CameraComponent::FarPlane, core::FieldFlags::Default,
                   "Far clip distance in meters")
            .Field("primary", "Primary", &CameraComponent::Primary, core::FieldFlags::Default,
                   "Marks the active viewpoint camera for RenderSync")
            .Build();
    return Desc;
}

const core::TypeDescriptor& DirectionalLightComponent::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<DirectionalLightComponent>("DirectionalLight",
                                                     "Scene directional sun light")
            .Field("sun_direction", "SunDirection", &DirectionalLightComponent::SunDirection,
                   core::FieldFlags::Default, "Normalized vector pointing toward the sun")
            .Field("color", "Color", &DirectionalLightComponent::Color, core::FieldFlags::Default,
                   "RGB light color")
            .Field("intensity", "Intensity", &DirectionalLightComponent::Intensity,
                   core::FieldFlags::Default, "Light intensity multiplier")
            .Build();
    return Desc;
}

const core::TypeDescriptor& KinematicMotionComponent::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<KinematicMotionComponent>(
            "KinematicMotion", "Deterministic fixed-timestep linear and angular motion")
            .Field("linear_velocity", "LinearVelocity", &KinematicMotionComponent::LinearVelocity,
                   core::FieldFlags::Default | core::FieldFlags::Replicated,
                   "World-space linear velocity [vx, vy, vz] in m/s")
            .Field("angular_velocity_rad", "AngularVelocityRad",
                   &KinematicMotionComponent::AngularVelocityRad,
                   core::FieldFlags::Default | core::FieldFlags::Replicated,
                   "Angular velocity [wx, wy, wz] in rad/s")
            .Field("enabled", "Enabled", &KinematicMotionComponent::Enabled,
                   core::FieldFlags::Default, "Enable motion integration during fixed ticks")
            .Build();
    return Desc;
}

}  // namespace plana::world
