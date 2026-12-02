#include "plana/world/Components.h"

#include <array>

namespace plana::world {

const core::TypeDescriptor& NameComponent::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<NameComponent>("Name", "Human/agent-readable entity name and tag")
            .Field(
                "name",
                "Name",
                &NameComponent::Name,
                core::FieldFlags::Default | core::FieldFlags::Replicated,
                "Entity display or lookup name"
            )
            .Field(
                "tag",
                "Tag",
                &NameComponent::Tag,
                core::FieldFlags::Default | core::FieldFlags::Replicated,
                "Optional grouping/category tag"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& TransformComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<TransformComponent>(
            "Transform",
            "64-bit open-world position (WorldPos64), orientation, and scale"
        )
            .Field(
                "position",
                "Position",
                &TransformComponent::Position,
                ReplicatedDefault,
                "WorldPos64 [x, y, z] coordinates in meters (float64)"
            )
            .Field(
                "rotation",
                "Rotation",
                &TransformComponent::Rotation,
                ReplicatedDefault,
                "Unit quaternion [w, x, y, z]"
            )
            .Field("scale", "Scale", &TransformComponent::Scale, ReplicatedDefault, "Non-uniform scale [x, y, z]")
            .Field(
                "parent_uuid",
                "ParentUuid",
                &TransformComponent::ParentUuid,
                ReplicatedDefault,
                "Optional parent entity UUID for hierarchical transform sync"
            )
            .Field(
                "local_offset",
                "LocalOffset",
                &TransformComponent::LocalOffset,
                ReplicatedDefault,
                "Local offset relative to parent when parent_uuid is valid"
            )
            .Field(
                "local_rotation",
                "LocalRotation",
                &TransformComponent::LocalRotation,
                ReplicatedDefault,
                "Local rotation relative to parent when parent_uuid is valid"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& ProceduralMeshComponent::DescribeType() {
    static const std::array<core::EnumEntry, 3> ShapeOptions = {{
        {.Name = "Box", .Value = static_cast<i64>(PrimitiveShape::Box)},
        {.Name = "Sphere", .Value = static_cast<i64>(PrimitiveShape::Sphere)},
        {.Name = "Plane", .Value = static_cast<i64>(PrimitiveShape::Plane)},
    }};

    static const core::TypeDescriptor Desc = core::TypeBuilder<ProceduralMeshComponent>(
                                                 "ProceduralMesh",
                                                 "Procedural primitive mesh renderer (Box, Sphere, Plane)"
    )
                                                 .EnumField(
                                                     "shape",
                                                     "Shape",
                                                     &ProceduralMeshComponent::Shape,
                                                     ShapeOptions,
                                                     core::FieldFlags::Default | core::FieldFlags::Replicated,
                                                     "Primitive geometry kind"
                                                 )
                                                 .Field(
                                                     "tint_color",
                                                     "TintColor",
                                                     &ProceduralMeshComponent::TintColor,
                                                     core::FieldFlags::Default,
                                                     "Linear RGBA albedo tint [r, g, b, a]"
                                                 )
                                                 .Field(
                                                     "uv_scale",
                                                     "UvScale",
                                                     &ProceduralMeshComponent::UvScale,
                                                     core::FieldFlags::Default,
                                                     "Texture UV tiling factor [u, v]"
                                                 )
                                                 .Field(
                                                     "use_checker_texture",
                                                     "UseCheckerTexture",
                                                     &ProceduralMeshComponent::UseCheckerTexture,
                                                     core::FieldFlags::Default,
                                                     "Sample bindless checkerboard pattern"
                                                 )
                                                 .Field(
                                                     "wireframe_debug",
                                                     "WireframeDebug",
                                                     &ProceduralMeshComponent::WireframeDebug,
                                                     core::FieldFlags::Default,
                                                     "Emit bounding wireframe lines into DebugDrawBuffer"
                                                 )
                                                 .Field(
                                                     "visible",
                                                     "Visible",
                                                     &ProceduralMeshComponent::Visible,
                                                     core::FieldFlags::Default | core::FieldFlags::Replicated,
                                                     "Whether this mesh is extracted into RenderScene"
                                                 )
                                                 .Build();
    return Desc;
}

const core::TypeDescriptor& StaticMeshComponent::DescribeType() {
    static const std::array<core::EnumEntry, 4> ShadingOptions = {{
        {.Name = "FromMaterial", .Value = static_cast<i64>(ShadingModelOverride::FromMaterial)},
        {.Name = "LitPbr", .Value = static_cast<i64>(ShadingModelOverride::LitPbr)},
        {.Name = "Unlit", .Value = static_cast<i64>(ShadingModelOverride::Unlit)},
        {.Name = "Toon", .Value = static_cast<i64>(ShadingModelOverride::Toon)},
    }};

    static const core::TypeDescriptor Desc =
        core::TypeBuilder<StaticMeshComponent>("StaticMesh", "Cooked static mesh or glTF model prefab renderer")
            .Field(
                "mesh_asset_path",
                "MeshAssetPath",
                &StaticMeshComponent::MeshAssetPath,
                core::FieldFlags::Default | core::FieldFlags::Replicated,
                "Logical cooked mesh/model key or .passet path"
            )
            .Field(
                "material_override_path",
                "MaterialOverridePath",
                &StaticMeshComponent::MaterialOverridePath,
                core::FieldFlags::Default,
                "Optional cooked material key or .passet override"
            )
            .Field(
                "tint_color",
                "TintColor",
                &StaticMeshComponent::TintColor,
                core::FieldFlags::Default,
                "Linear RGBA albedo tint [r, g, b, a]"
            )
            .Field(
                "uv_scale",
                "UvScale",
                &StaticMeshComponent::UvScale,
                core::FieldFlags::Default,
                "Texture UV tiling factor [u, v]"
            )
            .EnumField(
                "shading_override",
                "ShadingOverride",
                &StaticMeshComponent::ShadingOverride,
                ShadingOptions,
                core::FieldFlags::Default,
                "Debug/preview shading override; keep FromMaterial for unified scene materials"
            )
            .Field(
                "cast_shadows",
                "CastShadows",
                &StaticMeshComponent::CastShadows,
                core::FieldFlags::Default,
                "Include mesh in Cascaded Shadow Map depth passes"
            )
            .Field(
                "visible",
                "Visible",
                &StaticMeshComponent::Visible,
                core::FieldFlags::Default | core::FieldFlags::Replicated,
                "Whether this mesh is extracted into RenderScene"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& EnvironmentComponent::DescribeType() {
    static const core::TypeDescriptor Desc = core::TypeBuilder<EnvironmentComponent>(
                                                 "Environment",
                                                 "Split-Sum IBL sky environment and Cascaded Shadow Map settings"
    )
                                                 .Field(
                                                     "sky_zenith_color",
                                                     "SkyZenithColor",
                                                     &EnvironmentComponent::SkyZenithColor,
                                                     core::FieldFlags::Default,
                                                     "Linear HDR sky zenith color [r, g, b]"
                                                 )
                                                 .Field(
                                                     "sky_horizon_color",
                                                     "SkyHorizonColor",
                                                     &EnvironmentComponent::SkyHorizonColor,
                                                     core::FieldFlags::Default,
                                                     "Linear HDR sky horizon color [r, g, b]"
                                                 )
                                                 .Field(
                                                     "ground_color",
                                                     "GroundColor",
                                                     &EnvironmentComponent::GroundColor,
                                                     core::FieldFlags::Default,
                                                     "Lower hemisphere bounce albedo [r, g, b]"
                                                 )
                                                 .Field(
                                                     "ibl_intensity",
                                                     "IblIntensity",
                                                     &EnvironmentComponent::IblIntensity,
                                                     core::FieldFlags::Default,
                                                     "Split-Sum IBL ambient lighting multiplier"
                                                 )
                                                 .Field(
                                                     "shadow_max_distance",
                                                     "ShadowMaxDistance",
                                                     &EnvironmentComponent::ShadowMaxDistance,
                                                     core::FieldFlags::Default,
                                                     "Maximum view distance covered by CSM cascades in meters"
                                                 )
                                                 .Field(
                                                     "shadow_normal_bias",
                                                     "ShadowNormalBias",
                                                     &EnvironmentComponent::ShadowNormalBias,
                                                     core::FieldFlags::Default,
                                                     "World-space surface normal shadow bias in meters"
                                                 )
                                                 .Field(
                                                     "shadow_cascade_count",
                                                     "ShadowCascadeCount",
                                                     &EnvironmentComponent::ShadowCascadeCount,
                                                     core::FieldFlags::Default,
                                                     "Active CSM cascade count (1..4)"
                                                 )
                                                 .Field(
                                                     "shadow_map_resolution",
                                                     "ShadowMapResolution",
                                                     &EnvironmentComponent::ShadowMapResolution,
                                                     core::FieldFlags::Default,
                                                     "Per-cascade shadow map resolution in pixels"
                                                 )
                                                 .Field(
                                                     "toon_profile",
                                                     "ToonProfile",
                                                     &EnvironmentComponent::ToonProfile,
                                                     core::FieldFlags::Default | core::FieldFlags::LiveTunable,
                                                     "Character Toon look profile name ('toon' tuning domain)"
                                                 )
                                                 .Field(
                                                     "post_process_profile",
                                                     "PostProcessProfile",
                                                     &EnvironmentComponent::PostProcessProfile,
                                                     core::FieldFlags::Default | core::FieldFlags::LiveTunable,
                                                     "Post-processing look profile name ('postprocess' tuning domain)"
                                                 )
                                                 .Field(
                                                     "fog_profile",
                                                     "FogProfile",
                                                     &EnvironmentComponent::FogProfile,
                                                     core::FieldFlags::Default | core::FieldFlags::LiveTunable,
                                                     "Volumetric fog profile name ('environment' tuning domain)"
                                                 )
                                                 .Build();
    return Desc;
}

const core::TypeDescriptor& CameraComponent::DescribeType() {
    static const std::array<core::EnumEntry, 2> FocusModeOptions = {{
        {.Name = "Manual", .Value = static_cast<i64>(CameraFocusMode::Manual)},
        {.Name = "TrackTarget", .Value = static_cast<i64>(CameraFocusMode::TrackTarget)},
    }};
    constexpr core::FieldFlags LensFlags = core::FieldFlags::Default | core::FieldFlags::LiveTunable;

    static const core::TypeDescriptor Desc =
        core::TypeBuilder<CameraComponent>("Camera", "Perspective camera lens parameters")
            .Field(
                "fov_y_degrees",
                "FovYDegrees",
                &CameraComponent::FovYDegrees,
                core::FieldFlags::Default,
                "Vertical field of view in degrees"
            )
            .Field(
                "near_plane",
                "NearPlane",
                &CameraComponent::NearPlane,
                core::FieldFlags::Default,
                "Near clip distance in meters"
            )
            .Field(
                "far_plane",
                "FarPlane",
                &CameraComponent::FarPlane,
                core::FieldFlags::Default,
                "Far clip distance in meters"
            )
            .Field(
                "primary",
                "Primary",
                &CameraComponent::Primary,
                core::FieldFlags::Default,
                "Marks the active viewpoint camera for RenderSync"
            )
            .EnumField(
                "focus_mode",
                "FocusMode",
                &CameraComponent::FocusMode,
                FocusModeOptions,
                LensFlags,
                "Depth-of-field focus source: Manual distance or TrackTarget entity"
            )
            .Field(
                "focus_distance_m",
                "FocusDistanceM",
                &CameraComponent::FocusDistanceM,
                LensFlags,
                "Manual focus distance along the view axis in meters (TrackTarget fallback)"
            )
            .Field(
                "aperture_f_stop",
                "ApertureFStop",
                &CameraComponent::ApertureFStop,
                LensFlags,
                "Lens aperture f-number (smaller = shallower depth of field)"
            )
            .Field(
                "sensor_height_mm",
                "SensorHeightMm",
                &CameraComponent::SensorHeightMm,
                LensFlags,
                "Sensor height in millimeters (24 = full frame)"
            )
            .Field(
                "focus_target_uuid",
                "FocusTargetUuid",
                &CameraComponent::FocusTargetUuid,
                LensFlags,
                "Entity kept in focus when FocusMode is TrackTarget (humanoids: face center)"
            )
            .Field(
                "focus_smoothing_speed",
                "FocusSmoothingSpeed",
                &CameraComponent::FocusSmoothingSpeed,
                LensFlags,
                "Exponential focus-pull rate in 1/s (0 = snap each frame; ~4..10 = cinematic rack focus)"
            )
            .Field(
                "current_focus_distance_m",
                "CurrentFocusDistanceM",
                &CameraComponent::CurrentFocusDistanceM,
                core::FieldFlags::Inspectable,
                "Smoothed focus distance currently fed to the renderer"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& DirectionalLightComponent::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<DirectionalLightComponent>("DirectionalLight", "Scene directional sun light")
            .Field(
                "sun_direction",
                "SunDirection",
                &DirectionalLightComponent::SunDirection,
                core::FieldFlags::Default,
                "Normalized vector pointing toward the sun"
            )
            .Field("color", "Color", &DirectionalLightComponent::Color, core::FieldFlags::Default, "RGB light color")
            .Field(
                "intensity",
                "Intensity",
                &DirectionalLightComponent::Intensity,
                core::FieldFlags::Default,
                "Light intensity multiplier"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& PointLightComponent::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<PointLightComponent>("PointLight", "Omnidirectional local light at the entity position")
            .Field("enabled", "Enabled", &PointLightComponent::Enabled, core::FieldFlags::Default, "Light is on")
            .Field("color", "Color", &PointLightComponent::Color, core::FieldFlags::Default, "RGB light color")
            .Field(
                "intensity",
                "Intensity",
                &PointLightComponent::Intensity,
                core::FieldFlags::Default,
                "Radiance scale at 1 m (inverse-square falloff)"
            )
            .Field(
                "range_m",
                "RangeM",
                &PointLightComponent::RangeM,
                core::FieldFlags::Default,
                "Distance in meters where the light fades to zero"
            )
            .Field(
                "cast_shadows",
                "CastShadows",
                &PointLightComponent::CastShadows,
                core::FieldFlags::Default,
                "Reserved: point light shadows are not rendered yet"
            )
            .Field(
                "volumetric_scale",
                "VolumetricScale",
                &PointLightComponent::VolumetricScale,
                core::FieldFlags::Default,
                "Multiplier for volumetric scattering (0 = no beam)"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& SpotLightComponent::DescribeType() {
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<SpotLightComponent>("SpotLight", "Cone light shining along the entity's local +Z")
            .Field("enabled", "Enabled", &SpotLightComponent::Enabled, core::FieldFlags::Default, "Light is on")
            .Field("color", "Color", &SpotLightComponent::Color, core::FieldFlags::Default, "RGB light color")
            .Field(
                "intensity",
                "Intensity",
                &SpotLightComponent::Intensity,
                core::FieldFlags::Default,
                "Radiance scale at 1 m (inverse-square falloff)"
            )
            .Field(
                "range_m",
                "RangeM",
                &SpotLightComponent::RangeM,
                core::FieldFlags::Default,
                "Distance in meters where the light fades to zero"
            )
            .Field(
                "inner_cone_deg",
                "InnerConeDeg",
                &SpotLightComponent::InnerConeDeg,
                core::FieldFlags::Default,
                "Half-angle in degrees with full intensity"
            )
            .Field(
                "outer_cone_deg",
                "OuterConeDeg",
                &SpotLightComponent::OuterConeDeg,
                core::FieldFlags::Default,
                "Half-angle in degrees where the cone fades to zero"
            )
            .Field(
                "cast_shadows",
                "CastShadows",
                &SpotLightComponent::CastShadows,
                core::FieldFlags::Default,
                "Render a shadow map tile for this light"
            )
            .Field(
                "volumetric_scale",
                "VolumetricScale",
                &SpotLightComponent::VolumetricScale,
                core::FieldFlags::Default,
                "Multiplier for volumetric scattering (0 = no beam)"
            )
            .Field(
                "toon_key_light",
                "ToonKeyLight",
                &SpotLightComponent::ToonKeyLight,
                core::FieldFlags::Default,
                "Toon characters use this light instead of the sun as their key light"
            )
            .Build();
    return Desc;
}

const core::TypeDescriptor& KinematicMotionComponent::DescribeType() {
    static const core::TypeDescriptor Desc = core::TypeBuilder<KinematicMotionComponent>(
                                                 "KinematicMotion",
                                                 "Deterministic fixed-timestep linear and angular motion"
    )
                                                 .Field(
                                                     "linear_velocity",
                                                     "LinearVelocity",
                                                     &KinematicMotionComponent::LinearVelocity,
                                                     core::FieldFlags::Default | core::FieldFlags::Replicated,
                                                     "World-space linear velocity [vx, vy, vz] in m/s"
                                                 )
                                                 .Field(
                                                     "angular_velocity_rad",
                                                     "AngularVelocityRad",
                                                     &KinematicMotionComponent::AngularVelocityRad,
                                                     core::FieldFlags::Default | core::FieldFlags::Replicated,
                                                     "Angular velocity [wx, wy, wz] in rad/s"
                                                 )
                                                 .Field(
                                                     "enabled",
                                                     "Enabled",
                                                     &KinematicMotionComponent::Enabled,
                                                     core::FieldFlags::Default,
                                                     "Enable motion integration during fixed ticks"
                                                 )
                                                 .Build();
    return Desc;
}

}  // namespace plana::world
