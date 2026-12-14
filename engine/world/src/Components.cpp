#include "plana/world/Components.h"

#include <array>

#include "plana/world/Sound.h"
#include "plana/world/TimelineComponent.h"

namespace plana::world {

const core::TypeDescriptor& NameComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<NameComponent>("Name", "Human/agent-readable entity name")
            .Field(
                "Name",
                &NameComponent::Name,
                core::FieldFlags::Default | core::FieldFlags::Replicated,
                "Entity display or lookup name"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& TagComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TagComponent>("Tag", "Grouping word for people and agents; game systems cannot read it")
            .Field("Tag", &TagComponent::Tag, core::FieldFlags::Default, "Category such as Environment or Lighting")
            .Build();
    return Description;
}

const core::TypeDescriptor& TransformComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TransformComponent>(
            "Transform",
            "Placement relative to the ChildOf parent, or world placement without one: 64-bit position "
            "(WorldPosition64), orientation and scale. The world pose is GlobalTransform"
        )
            .Field(
                "Position",
                &TransformComponent::Position,
                ReplicatedDefault,
                "[x, y, z] in meters (float64), in the parent's space when the entity has a ChildOf parent"
            )
            .Field(
                "Rotation",
                &TransformComponent::Rotation,
                ReplicatedDefault,
                "Unit quaternion [w, x, y, z], relative to the ChildOf parent when it has one"
            )
            .Field(
                "Scale",
                &TransformComponent::Scale,
                ReplicatedDefault,
                "Non-uniform scale [x, y, z], multiplied by the ChildOf parent's when it has one"
            )
            .Field(
                "TeleportSerial",
                &TransformComponent::TeleportSerial,
                core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable,
                "Bump to mark a jump (respawn, teleport): frames drawn between ticks show the new place at once"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& ChildOfComponent::DescribeType() {
    constexpr core::FieldFlags ReplicatedDefault = core::FieldFlags::Default | core::FieldFlags::Replicated;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ChildOfComponent>(
            "ChildOf",
            "The entity's parent: its Transform is relative to the parent, and despawning the parent despawns it"
        )
            .Field("Parent", &ChildOfComponent::Parent, ReplicatedDefault, "Parent entity UUID")
            .Build();
    return Description;
}

std::span<const EntityId> ChildrenIndex::ChildrenOf(const core::Uuid& Parent) const noexcept {
    const auto Found = ChildrenByParent.find(Parent);
    return Found != ChildrenByParent.end() ? std::span<const EntityId>(Found->second) : std::span<const EntityId>{};
}

void ChildrenIndex::Add(EntityId Child, const ChildOfComponent& Value) {
    if (Value.Parent.Id.IsValid()) {
        ChildrenByParent[Value.Parent.Id].push_back(Child);
    }
}

void ChildrenIndex::Replace(EntityId Child, const ChildOfComponent& Old, const ChildOfComponent& New) {
    if (Old.Parent.Id != New.Parent.Id) {
        Remove(Child, Old);
        Add(Child, New);
    }
}

void ChildrenIndex::Remove(EntityId Child, const ChildOfComponent& Value) {
    const auto Found = ChildrenByParent.find(Value.Parent.Id);
    if (Found == ChildrenByParent.end()) {
        return;
    }
    std::erase(Found->second, Child);
    if (Found->second.empty()) {
        ChildrenByParent.erase(Found);
    }
}

const core::TypeDescriptor& BoneSocketComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<BoneSocketComponent>(
            "BoneSocket",
            "Hangs this child on a bone socket (or joint) of its ChildOf parent; its Transform is the offset from it"
        )
            .Requires<ChildOfComponent, TransformComponent>()
            .Field(
                "SocketName",
                &BoneSocketComponent::SocketName,
                core::FieldFlags::Default,
                "Avatar socket of the parent (RightHandSocket, LeftHandSocket, BackSocket, HeadSocket) or joint name"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& BoneSocketRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags Telemetry = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<BoneSocketRuntimeComponent>(
            "BoneSocketRuntime",
            "Where the BoneSocket's bone is this tick in the parent's own space (runtime only, written by animation)"
        )
            .MarkRuntimeOnly()
            .Field("Found", &BoneSocketRuntimeComponent::Found, Telemetry)
            .Field("OffsetM", &BoneSocketRuntimeComponent::OffsetM, Telemetry)
            .Field("Rotation", &BoneSocketRuntimeComponent::Rotation, Telemetry)
            .Field("Scale", &BoneSocketRuntimeComponent::Scale, Telemetry)
            .Build();
    return Description;
}

const core::TypeDescriptor& RuntimeSpawnedComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<RuntimeSpawnedComponent>(
            "RuntimeSpawned",
            "Made while the game ran (a prefab a system spawned, a joining player's Player), not by the scene: scene "
            "saves leave it out (runtime only)"
        )
            .MarkRuntimeOnly()
            .Build();
    return Description;
}

const core::TypeDescriptor& GlobalTransformComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<GlobalTransformComponent>(
            "GlobalTransform",
            "World pose computed from Transform and its parents by World::SyncTransforms (runtime only, read-only)"
        )
            .MarkRuntimeOnly()
            .Field(
                "Position",
                &GlobalTransformComponent::Position,
                core::FieldFlags::Inspectable,
                "World [x, y, z] in meters (float64)"
            )
            .Field(
                "Rotation",
                &GlobalTransformComponent::Rotation,
                core::FieldFlags::Inspectable,
                "World unit quaternion [w, x, y, z]"
            )
            .Field(
                "Scale",
                &GlobalTransformComponent::Scale,
                core::FieldFlags::Inspectable,
                "World scale [x, y, z] (per-axis product with the parents')"
            )
            .Field(
                "TeleportSerial",
                &GlobalTransformComponent::TeleportSerial,
                core::FieldFlags::Inspectable,
                "Sum of the Transform TeleportSerial of the entity and its parents"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& GlobalTransformRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags Telemetry = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<GlobalTransformRuntimeComponent>(
            "GlobalTransformRuntime",
            "GlobalTransform when the latest tick started; frames between ticks blend from it (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("Position", &GlobalTransformRuntimeComponent::Position, Telemetry)
            .Field("Rotation", &GlobalTransformRuntimeComponent::Rotation, Telemetry)
            .Field("Scale", &GlobalTransformRuntimeComponent::Scale, Telemetry)
            .Field("TeleportSerial", &GlobalTransformRuntimeComponent::TeleportSerial, Telemetry)
            .Field("CameraCutSerial", &GlobalTransformRuntimeComponent::CameraCutSerial, Telemetry)
            .Field("Tick", &GlobalTransformRuntimeComponent::Tick, Telemetry)
            .Build();
    return Description;
}

const core::TypeDescriptor& MeshComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<MeshComponent>(
            "Mesh",
            "Mesh the entity draws (cooked mesh / glTF prefab key or a built-in engine://primitives/<shape>); a "
            "skinned "
            "model also needs SkinnedMesh"
        )
            .Requires<TransformComponent>()
            .Field(
                "MeshAssetPath",
                &MeshComponent::MeshAssetPath,
                core::FieldFlags::Default | core::FieldFlags::Replicated,
                "Cooked mesh/model key, .passet path, or built-in engine://primitives/<shape> with <shape> = box, "
                "sphere, plane, capsule, cylinder, cone or ramp"
            )
            .Field(
                "CastShadows",
                &MeshComponent::CastShadows,
                core::FieldFlags::Default,
                "Include the mesh in shadow map depth passes"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& MaterialOverrideComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<MaterialOverrideComponent>(
            "MaterialOverride",
            "Per-entity material, tint, UV tiling and shading model of the Mesh (without it: the mesh's own material)"
        )
            .Requires<MeshComponent>()
            .Field(
                "MaterialAssetPath",
                &MaterialOverrideComponent::MaterialAssetPath,
                core::FieldFlags::Default,
                "Optional cooked material key, .passet override, or built-in engine://materials/checker (empty = mesh "
                "material; solid for primitives)"
            )
            .Field(
                "TintColor",
                &MaterialOverrideComponent::TintColor,
                core::FieldFlags::Default,
                "Linear RGBA albedo tint [r, g, b, a]"
            )
            .Field(
                "UvScale",
                &MaterialOverrideComponent::UvScale,
                core::FieldFlags::Default,
                "Texture UV tiling factor [u, v]"
            )
            .EnumField(
                "ShadingModel",
                &MaterialOverrideComponent::ShadingModel,
                core::FieldFlags::Default,
                "Debug/preview shading override; keep FromMaterial for unified scene materials"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& VisibilityComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<VisibilityComponent>(
            "Visibility",
            "Whether the entity is drawn: Inherited from its parent (without this component), Visible or Hidden"
        )
            .EnumField(
                "Value",
                &VisibilityComponent::Value,
                core::FieldFlags::Default | core::FieldFlags::Replicated,
                "Inherited follows the ChildOf parent, Visible shows it anyway, Hidden hides it and inheriting children"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& GlobalVisibilityComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<GlobalVisibilityComponent>(
            "GlobalVisibility",
            "Whether the entity is drawn once its parents' Visibility applies, by World::SyncTransforms (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field(
                "Visible",
                &GlobalVisibilityComponent::Visible,
                core::FieldFlags::Inspectable,
                "Drawn (its own Visibility and its parents' allow it)"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& EnvironmentComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<EnvironmentComponent>("Environment", "Split-Sum IBL sky environment and look profiles")
            .Field(
                "SkyZenithColor",
                &EnvironmentComponent::SkyZenithColor,
                core::FieldFlags::Default,
                "Linear HDR sky zenith color [r, g, b]"
            )
            .Field(
                "SkyHorizonColor",
                &EnvironmentComponent::SkyHorizonColor,
                core::FieldFlags::Default,
                "Linear HDR sky horizon color [r, g, b]"
            )
            .Field(
                "GroundColor",
                &EnvironmentComponent::GroundColor,
                core::FieldFlags::Default,
                "Lower hemisphere bounce albedo [r, g, b]"
            )
            .Field(
                "SkyLuminanceNits",
                &EnvironmentComponent::SkyLuminanceNits,
                core::FieldFlags::Default,
                "Sky luminance scale in cd/m2 (nits): brightness of the visible sky and of the ambient (IBL) light it "
                "casts "
                "(clear day sky ~ 28000 at EV100 14.5, night stage ~ 3 at EV100 5)"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& CameraComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<CameraComponent>(
            "Camera",
            "A view into the world; the lens is in Projection, Exposure, DepthOfField"
        )
            .Requires<TransformComponent>()
            .Field(
                "IsActive",
                &CameraComponent::IsActive,
                core::FieldFlags::Default,
                "Can be the active camera (the active one is the IsActive camera with the highest Order)"
            )
            .Field(
                "Order",
                &CameraComponent::Order,
                core::FieldFlags::Default,
                "Of the IsActive cameras, the highest Order is the active camera"
            )
            .Field(
                "CutSerial",
                &CameraComponent::CutSerial,
                core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable,
                "Bump to mark a camera cut: renderer TAA / fog / exposure history resets for the new view"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& ProjectionComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ProjectionComponent>("Projection", "Perspective projection of a camera")
            .Requires<CameraComponent>()
            .Field(
                "FovYDeg",
                &ProjectionComponent::FovYDeg,
                core::FieldFlags::Default,
                "Vertical field of view in degrees"
            )
            .Range(CameraMinFovYDeg.Value, CameraMaxFovYDeg.Value)
            .Step(0.5)
            .Field(
                "NearPlaneM",
                &ProjectionComponent::NearPlaneM,
                core::FieldFlags::Default,
                "Near clip distance in meters"
            )
            .AtLeast(0.01)
            .Step(0.01)
            .Field(
                "FarPlaneM",
                &ProjectionComponent::FarPlaneM,
                core::FieldFlags::Default,
                "Far clip distance in meters"
            )
            .AtLeast(0.0001)
            .Step(1.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& ExposureComponent::DescribeType() {
    constexpr core::FieldFlags LensFlags = core::FieldFlags::Default | core::FieldFlags::LiveTunable;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ExposureComponent>("Exposure", "Physical exposure of a camera")
            .Requires<CameraComponent>()
            .Field(
                "Ev100",
                &ExposureComponent::Ev100,
                LensFlags,
                "Camera exposure as EV100: higher = darker image (sunny day ~ 14.5, office ~ 8, night stage ~ 5). "
                "Light values are physical; brighten or darken the whole image here, not on the lights"
            )
            .Range(-10.0, 30.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& DepthOfFieldComponent::DescribeType() {
    constexpr core::FieldFlags LensFlags = core::FieldFlags::Default | core::FieldFlags::LiveTunable;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DepthOfFieldComponent>(
            "DepthOfField",
            "Bokeh depth of field of a camera (on while present) and its thin-lens focus"
        )
            .Requires<CameraComponent>()
            .Field(
                "FocusDistanceM",
                &DepthOfFieldComponent::FocusDistanceM,
                LensFlags,
                "Focus distance along the view axis in meters while no FocusTarget is set or found"
            )
            .AtLeast(0.05)
            .Step(0.05)
            .Field(
                "ApertureFStop",
                &DepthOfFieldComponent::ApertureFStop,
                LensFlags,
                "Lens aperture f-number (smaller = shallower depth of field)"
            )
            .Range(0.5, 64.0)
            .Step(0.1)
            .Field(
                "SensorHeightMm",
                &DepthOfFieldComponent::SensorHeightMm,
                LensFlags,
                "Sensor height in millimeters (24 = full frame)"
            )
            .Range(4.0, 100.0)
            .Step(0.5)
            .Field(
                "FocusTarget",
                &DepthOfFieldComponent::FocusTarget,
                LensFlags,
                "Entity kept in focus (humanoids: face center); unset = FocusDistanceM"
            )
            .Field(
                "FocusSmoothingPerSec",
                &DepthOfFieldComponent::FocusSmoothingPerSec,
                LensFlags,
                "Exponential focus-pull rate in 1/s (0 = snap each frame; ~4..10 = cinematic rack focus)"
            )
            .AtLeast(0.0)
            .Step(0.1)
            .Build();
    return Description;
}

const core::TypeDescriptor& DepthOfFieldRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags Telemetry = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DepthOfFieldRuntimeComponent>(
            "DepthOfFieldRuntime",
            "Focus distance render_extract.camera_focus feeds the renderer (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("FocusDistanceM", &DepthOfFieldRuntimeComponent::FocusDistanceM, Telemetry)
            .Field("CutSerial", &DepthOfFieldRuntimeComponent::CutSerial, Telemetry)
            .Build();
    return Description;
}

const core::TypeDescriptor& FreeFlyCameraComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<FreeFlyCameraComponent>(
            "FreeFlyCamera",
            "Moved by the free-fly controls (right mouse + WASD) while it is the active camera"
        )
            .Requires<CameraComponent>()
            .Field(
                "MoveSpeedMps",
                &FreeFlyCameraComponent::MoveSpeedMps,
                core::FieldFlags::Default,
                "Flying speed in m/s"
            )
            .AtLeast(0.0)
            .Field(
                "SprintMultiplier",
                &FreeFlyCameraComponent::SprintMultiplier,
                core::FieldFlags::Default,
                "Speed multiplier while sprint is held"
            )
            .AtLeast(0.0)
            .Field(
                "LookTurnPerPixelRad",
                &FreeFlyCameraComponent::LookTurnPerPixelRad,
                core::FieldFlags::Default,
                "Turn in radians per pixel of mouse movement"
            )
            .AtLeast(0.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& DirectionalLightComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DirectionalLightComponent>(
            "DirectionalLight",
            "Scene directional sun light, shining along its entity's forward (-Z of its Transform rotation)"
        )
            .Requires<TransformComponent>()
            .Field("Enabled", &DirectionalLightComponent::Enabled, core::FieldFlags::Default, "Light is on")
            .Field("Color", &DirectionalLightComponent::Color, core::FieldFlags::Default, "RGB light color")
            .AtLeast(0.0)
            .Field(
                "IlluminanceLux",
                &DirectionalLightComponent::IlluminanceLux,
                core::FieldFlags::Default,
                "Illuminance in lux on a surface facing the light (direct sun ~ 100000, overcast ~ 1000, "
                "full moon ~ 0.3)"
            )
            .AtLeast(0.0)
            .Step(100.0)
            .Field(
                "ShadowMaxDistanceM",
                &DirectionalLightComponent::ShadowMaxDistanceM,
                core::FieldFlags::Default,
                "Maximum view distance covered by CSM cascades in meters"
            )
            .AtLeast(0.0)
            .Step(1.0)
            .Field(
                "ShadowNormalBias",
                &DirectionalLightComponent::ShadowNormalBias,
                core::FieldFlags::Default,
                "World-space surface normal shadow bias in meters"
            )
            .Field(
                "ShadowCascadeCount",
                &DirectionalLightComponent::ShadowCascadeCount,
                core::FieldFlags::Default,
                "Active CSM cascade count (1..4)"
            )
            .Range(1.0, 4.0)
            .Field(
                "ContactShadowLengthM",
                &DirectionalLightComponent::ContactShadowLengthM,
                core::FieldFlags::Default,
                "Screen-space contact shadow ray length in meters toward the sun (0 = off, 0.1..0.2 typical for "
                "characters)"
            )
            .AtLeast(0.0)
            .Step(0.01)
            .Build();
    return Description;
}

const core::TypeDescriptor& DirectionalLightRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags Telemetry = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DirectionalLightRuntimeComponent>(
            "DirectionalLightRuntime",
            "Color and rotation a timeline keys on the light this tick (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("ColorKeyed", &DirectionalLightRuntimeComponent::ColorKeyed, Telemetry)
            .Field("Color", &DirectionalLightRuntimeComponent::Color, Telemetry)
            .Field("RotationKeyed", &DirectionalLightRuntimeComponent::RotationKeyed, Telemetry)
            .Field("Rotation", &DirectionalLightRuntimeComponent::Rotation, Telemetry)
            .Build();
    return Description;
}

const core::TypeDescriptor& PointLightComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<PointLightComponent>("PointLight", "Omnidirectional local light at the entity position")
            .Requires<TransformComponent>()
            .Field("Enabled", &PointLightComponent::Enabled, core::FieldFlags::Default, "Light is on")
            .Field("Color", &PointLightComponent::Color, core::FieldFlags::Default, "RGB light color")
            .AtLeast(0.0)
            .Field(
                "IntensityLm",
                &PointLightComponent::IntensityLm,
                core::FieldFlags::Default,
                "Luminous power in lumens, emitted in all directions (60 W bulb ~ 800, stage wash ~ 1000)"
            )
            .AtLeast(0.0)
            .Step(10.0)
            .Field(
                "RangeM",
                &PointLightComponent::RangeM,
                core::FieldFlags::Default,
                "Distance in meters where the light fades to zero"
            )
            .AtLeast(0.0)
            .Step(0.1)
            .Field(
                "CastShadows",
                &PointLightComponent::CastShadows,
                core::FieldFlags::Default,
                "Render six cube face shadow map tiles for this light"
            )
            .Field(
                "VolumetricScale",
                &PointLightComponent::VolumetricScale,
                core::FieldFlags::Default,
                "Multiplier for volumetric scattering (0 = no beam)"
            )
            .AtLeast(0.0)
            .Step(0.05)
            .Build();
    return Description;
}

const core::TypeDescriptor& ReflectionProbeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ReflectionProbeComponent>(
            "ReflectionProbe",
            "Axis-aligned box that lights its inside with cubemaps captured at the entity position"
        )
            .Requires<TransformComponent>()
            .Field("Enabled", &ReflectionProbeComponent::Enabled, core::FieldFlags::Default, "Probe is used")
            .Field(
                "HalfExtentsM",
                &ReflectionProbeComponent::HalfExtentsM,
                core::FieldFlags::Default,
                "Half size of the influence box in meters (world axes; rotation and scale are ignored)"
            )
            .AtLeast(0.0)
            .Step(0.1)
            .Field(
                "BlendDistanceM",
                &ReflectionProbeComponent::BlendDistanceM,
                core::FieldFlags::Default,
                "Distance inside the box faces over which the probe fades into the sky light or a larger probe"
            )
            .AtLeast(0.0)
            .Step(0.05)
            .Field(
                "RecaptureSerial",
                &ReflectionProbeComponent::RecaptureSerial,
                core::FieldFlags::Default,
                "Bumped by MarkRecapture(); a change forces a recapture"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& GiVolumeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<GiVolumeComponent>(
            "GiVolume",
            "Axis-aligned box of realtime GI probes that light its inside with bounced light (needs GPU ray tracing)"
        )
            .Requires<TransformComponent>()
            .Field("Enabled", &GiVolumeComponent::Enabled, core::FieldFlags::Default, "Volume is used")
            .Field(
                "HalfExtentsM",
                &GiVolumeComponent::HalfExtentsM,
                core::FieldFlags::Default,
                "Half size of the probe box in meters (world axes; rotation and scale are ignored)"
            )
            .AtLeast(0.0)
            .Step(0.1)
            .Field(
                "ProbeSpacingM",
                &GiVolumeComponent::ProbeSpacingM,
                core::FieldFlags::Default,
                "Distance between neighboring probes in meters (smaller = finer light, more probes to update)"
            )
            .AtLeast(0.1)
            .Step(0.05)
            .Build();
    return Description;
}

const core::TypeDescriptor& DecalComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DecalComponent>(
            "Decal",
            "Texture projected along the entity's forward (local -Z) onto the surfaces inside a box"
        )
            .Requires<TransformComponent>()
            .Field("Enabled", &DecalComponent::Enabled, core::FieldFlags::Default, "Decal is drawn")
            .Field(
                "BaseColorTexturePath",
                &DecalComponent::BaseColorTexturePath,
                core::FieldFlags::Default,
                "Cooked texture key whose color replaces the surface's base color where its alpha covers, image top "
                "toward local +Y, e.g. engine://decals/painted_arrow"
            )
            .Field("Color", &DecalComponent::Color, core::FieldFlags::Default, "RGB tint multiplying the texture")
            .AtLeast(0.0)
            .Field(
                "Opacity",
                &DecalComponent::Opacity,
                core::FieldFlags::Default,
                "How much of the texture's coverage replaces the surface (0 = invisible)"
            )
            .Range(0.0, 1.0)
            .Step(0.05)
            .Field(
                "Roughness",
                &DecalComponent::Roughness,
                core::FieldFlags::Default,
                "Roughness the covered surface moves toward by RoughnessBlend"
            )
            .Range(0.0, 1.0)
            .Step(0.05)
            .Field(
                "RoughnessBlend",
                &DecalComponent::RoughnessBlend,
                core::FieldFlags::Default,
                "How far the covered surface's roughness moves toward Roughness (0 = keeps its own)"
            )
            .Range(0.0, 1.0)
            .Step(0.05)
            .Field(
                "SizeM",
                &DecalComponent::SizeM,
                core::FieldFlags::Default,
                "Box size in meters: width (local X), height (local Y) and projection depth (local Z), centered "
                "on the entity"
            )
            .AtLeast(0.0)
            .Step(0.05)
            .Field(
                "FadeStartAngleDeg",
                &DecalComponent::FadeStartAngleDeg,
                core::FieldFlags::Default,
                "Angle in degrees between a surface's normal and the way back toward the decal where the decal "
                "starts to fade"
            )
            .Range(0.0, 90.0)
            .Step(1.0)
            .Field(
                "FadeEndAngleDeg",
                &DecalComponent::FadeEndAngleDeg,
                core::FieldFlags::Default,
                "Angle in degrees past which surfaces get none of the decal"
            )
            .Range(0.0, 90.0)
            .Step(1.0)
            .Field(
                "SortOrder",
                &DecalComponent::SortOrder,
                core::FieldFlags::Default,
                "Decals with a higher order lie on top of overlapping ones"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& SpotLightComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SpotLightComponent>("SpotLight", "Cone light shining along the entity's forward (local -Z)")
            .Requires<TransformComponent>()
            .Field("Enabled", &SpotLightComponent::Enabled, core::FieldFlags::Default, "Light is on")
            .Field("Color", &SpotLightComponent::Color, core::FieldFlags::Default, "RGB light color")
            .AtLeast(0.0)
            .Field(
                "IntensityLm",
                &SpotLightComponent::IntensityLm,
                core::FieldFlags::Default,
                "Lumens of an equivalent point light (cone angles do not change brightness, as in Unreal and "
                "Bevy); a fixture's datasheet lumens convert with SpotLumensFromFixtureLumens"
            )
            .AtLeast(0.0)
            .Step(10.0)
            .Field(
                "RangeM",
                &SpotLightComponent::RangeM,
                core::FieldFlags::Default,
                "Distance in meters where the light fades to zero"
            )
            .AtLeast(0.0)
            .Step(0.1)
            .Field(
                "InnerConeDeg",
                &SpotLightComponent::InnerConeDeg,
                core::FieldFlags::Default,
                "Half-angle in degrees with full intensity"
            )
            .Range(0.0, 90.0)
            .Step(0.5)
            .Field(
                "OuterConeDeg",
                &SpotLightComponent::OuterConeDeg,
                core::FieldFlags::Default,
                "Half-angle in degrees where the cone fades to zero"
            )
            .Range(0.0, 90.0)
            .Step(0.5)
            .Field(
                "CastShadows",
                &SpotLightComponent::CastShadows,
                core::FieldFlags::Default,
                "Render a shadow map tile for this light"
            )
            .Field(
                "VolumetricScale",
                &SpotLightComponent::VolumetricScale,
                core::FieldFlags::Default,
                "Multiplier for volumetric scattering (0 = no beam)"
            )
            .AtLeast(0.0)
            .Step(0.05)
            .Field(
                "ToonKeyLight",
                &SpotLightComponent::ToonKeyLight,
                core::FieldFlags::Default,
                "Toon characters use this light instead of the sun as their key light"
            )
            .Field(
                "CookieTexturePath",
                &SpotLightComponent::CookieTexturePath,
                core::FieldFlags::Default,
                "Cooked texture key of a light cookie projected along the cone (fitted around the outer cone, top "
                "toward the light's local +Y), tinting the light by its color, e.g. engine://lights/cookies/flashlight "
                "(empty = none)"
            )
            .Field(
                "IesProfilePath",
                &SpotLightComponent::IesProfilePath,
                core::FieldFlags::Default,
                "Cooked key of an IES light profile scaling the light's brightness per direction (its brightest "
                "direction at full intensity), e.g. engine://lights/ies/downlight (empty = none)"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& TimelineSeekRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<TimelineSeekRequest>("TimelineSeekRequest", "Jumps a timeline to a time")
            .Field("Target", &TimelineSeekRequest::Target, core::FieldFlags::Default, "Entity with a Timeline")
            .Field("TimeSec", &TimelineSeekRequest::TimeSec, core::FieldFlags::Default, "Timeline time")
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SoundPlayRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SoundPlayRequest>("SoundPlayRequest", "Plays a sound once at an entity, or in 2D")
            .Field("Cue", &SoundPlayRequest::Cue, core::FieldFlags::Default, "Sound cue")
            .Field("Emitter", &SoundPlayRequest::Emitter, core::FieldFlags::Default, "Entity it plays at and follows")
            .Field("Spatial", &SoundPlayRequest::Spatial, core::FieldFlags::Default, "False: 2D, no emitter")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& AmbientSoundComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<AmbientSoundComponent>(
            "AmbientSound",
            "A sound of a place, played at the entity: looping, or once every random interval"
        )
            .Field("Cue", &AmbientSoundComponent::Cue)
            .Field("Looping", &AmbientSoundComponent::Looping)
            .Field("MinIntervalSec", &AmbientSoundComponent::MinIntervalSec)
            .AtLeast(0.0)
            .Field("MaxIntervalSec", &AmbientSoundComponent::MaxIntervalSec)
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ReverbZoneComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ReverbZoneComponent>(
            "ReverbZone",
            "A room's reverb, heard while the active camera is inside its box"
        )
            .Field("HalfExtentsM", &ReverbZoneComponent::HalfExtentsM)
            .Field("DecaySec", &ReverbZoneComponent::DecaySec)
            .AtLeast(0.05)
            .Field("WetDb", &ReverbZoneComponent::WetDb)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& FootstepSoundComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FootstepSoundComponent>(
            "FootstepSound",
            "Plays a sound cue at an animated entity on each Footstep notify of its animation"
        )
            .Field("Cue", &FootstepSoundComponent::Cue)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& TimelineComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TimelineComponent>(
            "Timeline",
            "Plays cooked clips on bound performer / camera / light entities against the audio clock."
        )
            .Field("ClipPath", &TimelineComponent::ClipPath)
            .Field(
                "CameraClipPath",
                &TimelineComponent::CameraClipPath,
                core::FieldFlags::Default,
                "Clip with the camera / light channels; empty = use clip"
            )
            .Field("AudioPath", &TimelineComponent::AudioPath)
            .Field("AudioOffsetSec", &TimelineComponent::AudioOffsetSec)
            .Field("Performer", &TimelineComponent::Performer)
            .Field("Camera", &TimelineComponent::Camera)
            .Field("Light", &TimelineComponent::Light)
            .Field("Playing", &TimelineComponent::Playing)
            .Build();
    return Description;
}
const core::TypeDescriptor& TimelineRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags Telemetry = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TimelineRuntimeComponent>(
            "TimelineRuntime",
            "Time, length and load state runtime.timeline computed (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("TimeSec", &TimelineRuntimeComponent::TimeSec, Telemetry)
            .Field("DurationSec", &TimelineRuntimeComponent::DurationSec, Telemetry)
            .Field("AtEnd", &TimelineRuntimeComponent::AtEnd, Telemetry)
            .Field("AnchorTimeSec", &TimelineRuntimeComponent::AnchorTimeSec, Telemetry)
            .Field("AnchorClockFrames", &TimelineRuntimeComponent::AnchorClockFrames, Telemetry)
            .Field("Anchored", &TimelineRuntimeComponent::Anchored, Telemetry)
            .Field("CutCount", &TimelineRuntimeComponent::CutCount, Telemetry)
            .Field("SeekCount", &TimelineRuntimeComponent::SeekCount, Telemetry)
            .Field("ClipReady", &TimelineRuntimeComponent::ClipReady, Telemetry)
            .Field("AudioReady", &TimelineRuntimeComponent::AudioReady, Telemetry)
            .Build();
    return Description;
}

}  // namespace plana::world
