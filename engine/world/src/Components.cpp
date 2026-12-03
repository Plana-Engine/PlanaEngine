#include "plana/world/Components.h"

#include <array>

#include "plana/world/TimelineComponent.h"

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

const core::TypeDescriptor& StaticMeshComponent::DescribeType() {
    static const std::array<core::EnumEntry, 4> ShadingOptions = {{
        {.Name = "FromMaterial", .Value = static_cast<i64>(ShadingModelOverride::FromMaterial)},
        {.Name = "LitPbr", .Value = static_cast<i64>(ShadingModelOverride::LitPbr)},
        {.Name = "Unlit", .Value = static_cast<i64>(ShadingModelOverride::Unlit)},
        {.Name = "Toon", .Value = static_cast<i64>(ShadingModelOverride::Toon)},
    }};

    static const core::TypeDescriptor Desc =
        core::TypeBuilder<StaticMeshComponent>(
            "StaticMesh",
            "Static mesh renderer (cooked mesh / glTF prefab key or engine://primitives/box|sphere|plane)"
        )
            .Field(
                "mesh_asset_path",
                "MeshAssetPath",
                &StaticMeshComponent::MeshAssetPath,
                core::FieldFlags::Default | core::FieldFlags::Replicated,
                "Cooked mesh/model key, .passet path, or built-in engine://primitives/box|sphere|plane"
            )
            .Field(
                "material_override_path",
                "MaterialOverridePath",
                &StaticMeshComponent::MaterialOverridePath,
                core::FieldFlags::Default,
                "Optional cooked material key, .passet override, or built-in engine://materials/checker (empty = mesh "
                "material; solid for primitives)"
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
                "wireframe_debug",
                "WireframeDebug",
                &StaticMeshComponent::WireframeDebug,
                core::FieldFlags::Default,
                "Draw a debug wire box of the unit cube scaled by the transform"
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
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<EnvironmentComponent>("Environment", "Split-Sum IBL sky environment and look profiles")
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
                "sky_luminance_nits",
                "SkyLuminanceNits",
                &EnvironmentComponent::SkyLuminanceNits,
                core::FieldFlags::Default,
                "Sky luminance scale in cd/m2 (nits): brightness of the visible sky and of the ambient (IBL) light it "
                "casts "
                "(clear day sky ~ 28000 at EV100 14.5, night stage ~ 3 at EV100 5)"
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
            .Field(
                "exposure_ev100",
                "ExposureEv100",
                &CameraComponent::ExposureEv100,
                LensFlags,
                "Camera exposure as EV100: higher = darker image (sunny day ~ 14.5, office ~ 8, night stage ~ 5). "
                "Light values are physical; brighten or darken the whole image here, not on the lights"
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
            .Field(
                "cut_serial",
                "CutSerial",
                &CameraComponent::CutSerial,
                core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable,
                "Bump to mark a camera cut: renderer TAA / fog / exposure history resets for the new view"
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
                "illuminance_lux",
                "IlluminanceLux",
                &DirectionalLightComponent::IlluminanceLux,
                core::FieldFlags::Default,
                "Illuminance in lux on a surface facing the light (direct sun ~ 100000, overcast ~ 1000, "
                "full moon ~ 0.3)"
            )
            .Field(
                "shadow_max_distance",
                "ShadowMaxDistance",
                &DirectionalLightComponent::ShadowMaxDistance,
                core::FieldFlags::Default,
                "Maximum view distance covered by CSM cascades in meters"
            )
            .Field(
                "shadow_normal_bias",
                "ShadowNormalBias",
                &DirectionalLightComponent::ShadowNormalBias,
                core::FieldFlags::Default,
                "World-space surface normal shadow bias in meters"
            )
            .Field(
                "shadow_cascade_count",
                "ShadowCascadeCount",
                &DirectionalLightComponent::ShadowCascadeCount,
                core::FieldFlags::Default,
                "Active CSM cascade count (1..4)"
            )
            .Field(
                "shadow_map_resolution",
                "ShadowMapResolution",
                &DirectionalLightComponent::ShadowMapResolution,
                core::FieldFlags::Default,
                "Per-cascade shadow map resolution in pixels"
            )
            .Field(
                "contact_shadow_length_m",
                "ContactShadowLengthM",
                &DirectionalLightComponent::ContactShadowLengthM,
                core::FieldFlags::Default,
                "Screen-space contact shadow ray length in meters toward the sun (0 = off, 0.1..0.2 typical for "
                "characters)"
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
                "intensity_lm",
                "IntensityLm",
                &PointLightComponent::IntensityLm,
                core::FieldFlags::Default,
                "Luminous power in lumens, emitted in all directions (60 W bulb ~ 800, stage wash ~ 1000)"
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
                "intensity_lm",
                "IntensityLm",
                &SpotLightComponent::IntensityLm,
                core::FieldFlags::Default,
                "Lumens of an equivalent point light (cone angles do not change brightness, as in Unreal and "
                "Bevy); a fixture's datasheet lumens convert with SpotLumensFromFixtureLumens"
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

const core::TypeDescriptor& TimelineComponent::DescribeType() {
    constexpr core::FieldFlags Telemetry = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Desc =
        core::TypeBuilder<TimelineComponent>(
            "Timeline",
            "Plays cooked clips on bound performer / camera / light entities against the audio clock (M8)."
        )
            .Field("clip", "ClipPath", &TimelineComponent::ClipPath)
            .Field(
                "camera_clip",
                "CameraClipPath",
                &TimelineComponent::CameraClipPath,
                core::FieldFlags::Default,
                "Clip with the camera / light channels; empty = use clip"
            )
            .Field("audio", "AudioPath", &TimelineComponent::AudioPath)
            .Field("audio_offset_seconds", "AudioOffsetSeconds", &TimelineComponent::AudioOffsetSeconds)
            .Field("performer", "Performer", &TimelineComponent::Performer)
            .Field("camera", "Camera", &TimelineComponent::Camera)
            .Field("light", "Light", &TimelineComponent::Light)
            .Field("playing", "Playing", &TimelineComponent::Playing)
            .Field(
                "seek_request_seconds",
                "SeekRequestSeconds",
                &TimelineComponent::SeekRequestSeconds,
                core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable,
                "Set >= 0 to seek on the next tick"
            )
            .Field("time_seconds", "TimeSeconds", &TimelineComponent::TimeSeconds, Telemetry)
            .Field("duration_seconds", "DurationSeconds", &TimelineComponent::DurationSeconds, Telemetry)
            .Field("anchor_time_seconds", "AnchorTimeSeconds", &TimelineComponent::AnchorTimeSeconds, Telemetry)
            .Field("anchor_clock_frames", "AnchorClockFrames", &TimelineComponent::AnchorClockFrames, Telemetry)
            .Field("anchored", "Anchored", &TimelineComponent::Anchored, Telemetry)
            .Field("cut_count", "CutCount", &TimelineComponent::CutCount, Telemetry)
            .Field("seek_count", "SeekCount", &TimelineComponent::SeekCount, Telemetry)
            .Field("clip_ready", "ClipReady", &TimelineComponent::ClipReady, Telemetry)
            .Field("audio_ready", "AudioReady", &TimelineComponent::AudioReady, Telemetry)
            .Build();
    return Desc;
}

}  // namespace plana::world
