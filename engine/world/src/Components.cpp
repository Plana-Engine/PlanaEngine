#include "plana/world/Components.h"

#include <array>

#include "plana/world/Particles.h"
#include "plana/world/Replication.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/Sound.h"

namespace plana::world {

const core::TypeDescriptor& NameComponent::DescribeType() {
    static const core::TypeDescriptor Description = core::TypeBuilder<NameComponent>("Human/agent-readable entity name")
                                                        .Field("Name", &NameComponent::Name)
                                                        .Describe("Entity display or lookup name")
                                                        .Build();
    return Description;
}

const core::TypeDescriptor& TagComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TagComponent>("Grouping word for people and agents; game systems cannot read it")
            .Field("Tag", &TagComponent::Tag)
            .Describe("Category such as Environment or Lighting")
            .Build();
    return Description;
}

const core::TypeDescriptor& TransformComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TransformComponent>(
            "Placement relative to the ChildOf parent, or world placement without one: 64-bit position "
            "(WorldPosition64), orientation and scale. The world pose is GlobalTransform"
        )
            .Field(
                "Position",
                &TransformComponent::Position,
                core::Replicated{.DecidedBy = core::FieldDecider::Owner, .Precision = 0.001}
            )
            .Describe("[x, y, z] in meters (float64), in the parent's space when the entity has a ChildOf parent")
            .Field(
                "Rotation",
                &TransformComponent::Rotation,
                core::Replicated{.DecidedBy = core::FieldDecider::Owner, .Precision = 0.0002}
            )
            .Describe(
                "Degrees [pitch, yaw, roll] (applied yaw, then pitch, then roll), relative to the ChildOf parent when "
                "it has one"
            )
            .Field("Scale", &TransformComponent::Scale, core::Replicated{.Precision = 0.001})
            .Describe("Non-uniform scale [x, y, z], multiplied by the ChildOf parent's when it has one")
            .Field(
                "TeleportSerial",
                &TransformComponent::TeleportSerial,
                core::Replicated{.DecidedBy = core::FieldDecider::Owner}
            )
            .Transient()
            .Describe(
                "Bump to mark a jump (respawn, teleport): frames drawn between ticks show the new place at once, and a "
                "kinematic body is put there instead of pushing what lies between"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& ChildOfComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ChildOfComponent>(
            "The entity's parent: its Transform is relative to the parent, and despawning the parent despawns it"
        )
            .Field("Parent", &ChildOfComponent::Parent, core::Replicated{})
            .Describe("Parent entity UUID")
            .Build();
    return Description;
}

const core::TypeDescriptor& BoneSocketComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<BoneSocketComponent>(
            "Hangs this child on a bone socket (or joint) of its ChildOf parent; its Transform is the offset from it"
        )
            .Requires<ChildOfComponent, TransformComponent>()
            .Field("SocketName", &BoneSocketComponent::SocketName, core::Replicated{})
            .Describe(
                "Avatar socket of the parent (RightHandSocket, LeftHandSocket, BackSocket, HeadSocket) or joint name"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& FollowLagComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<FollowLagComponent>(
            "Lets an entity trail softly behind what it follows: a child its ChildOf parent, a ThirdPersonCamera or "
            "FixedAngleCamera its target. Only the position trails, turning is never delayed; a teleport, a camera cut "
            "or something new to follow starts without a lag"
        )
            .Requires<TransformComponent>()
            .Field("CatchUpRatePerSec", &FollowLagComponent::CatchUpRatePerSec)
            .Describe(
                "How fast it catches up; at a steady speed it trails by about speed / rate, so 5 m/s at 10 is 0.5 m"
            )
            .AtLeast(0.1)
            .Field("MaxDistanceM", &FollowLagComponent::MaxDistanceM)
            .Describe("It never trails by more than this, however fast the followed entity moves")
            .AtLeast(0.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& FollowLagRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<FollowLagRuntimeComponent>("How far a FollowLag trails, now and one tick ago (runtime only)")
            .Field("BehindM", &FollowLagRuntimeComponent::BehindM)
            .Field("PreviousBehindM", &FollowLagRuntimeComponent::PreviousBehindM)
            .Field("Followed", &FollowLagRuntimeComponent::Followed)
            .Field("FollowedPoint", &FollowLagRuntimeComponent::FollowedPoint)
            .Describe("Where the entity would be without the lag")
            .Field("CutSerial", &FollowLagRuntimeComponent::CutSerial)
            .Describe("Sum of the teleport and camera cut serials; the lag starts over when it changes")
            .Field("FollowsNothing", &FollowLagRuntimeComponent::FollowsNothing)
            .Build();
    return Description;
}

const core::TypeDescriptor& BoneSocketRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<BoneSocketRuntimeComponent>(
            "Where the BoneSocket's bone is this tick in the parent's own space (runtime only, written by animation)"
        )
            .Field("Found", &BoneSocketRuntimeComponent::Found)
            .Field("OffsetM", &BoneSocketRuntimeComponent::OffsetM)
            .Field("Rotation", &BoneSocketRuntimeComponent::Rotation)
            .Field("Scale", &BoneSocketRuntimeComponent::Scale)
            .Build();
    return Description;
}

const core::TypeDescriptor& ReplicatedComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ReplicatedComponent>(
            "In a multiplayer game every machine has this entity and sees its replicated fields. The engine adds it to "
            "characters, moving bodies and everything with a replicated field; add it by hand only to an entity that "
            "nothing but a game system moves"
        )
            .Field("OwnerPeer", &ReplicatedComponent::OwnerPeer)
            .ReadOnlyNotSaved()
            .Describe("Number of the machine that steers it, 0 for the host")
            .Field("DespawnedHere", &ReplicatedComponent::DespawnedHere)
            .ReadOnlyNotSaved()
            .Describe("A rule on this machine despawned it; it goes when the host despawns it")
            .Build();
    return Description;
}

const core::TypeDescriptor& RuntimeSpawnedComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<RuntimeSpawnedComponent>(
            "Made while the game ran (a prefab a system spawned, a joining player's Player), not by the scene: scene "
            "saves leave it out (runtime only)"
        )
            .MarkRuntimeOnly()
            .MarkFixedAtSpawn()
            .Build();
    return Description;
}

const core::TypeDescriptor& GlobalTransformComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<GlobalTransformComponent>(
            "World pose computed from Transform and its parents by World::SyncTransforms (runtime only, read-only)"
        )
            .MarkRuntimeOnly()
            .Field("Position", &GlobalTransformComponent::Position)
            .Describe("World [x, y, z] in meters (float64)")
            .Field("Rotation", &GlobalTransformComponent::Rotation)
            .Describe("World rotation, degrees [pitch, yaw, roll]")
            .Field("Scale", &GlobalTransformComponent::Scale)
            .Describe("World scale [x, y, z] (per-axis product with the parents')")
            .Field("TeleportSerial", &GlobalTransformComponent::TeleportSerial)
            .Describe("Sum of the Transform TeleportSerial of the entity and its parents")
            .Build();
    return Description;
}

const core::TypeDescriptor& PreviousGlobalTransformRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<PreviousGlobalTransformRuntimeComponent>(
            "GlobalTransform when the latest tick started; frames between ticks blend from it (runtime only)"
        )
            .Field("Position", &PreviousGlobalTransformRuntimeComponent::Position)
            .Field("Rotation", &PreviousGlobalTransformRuntimeComponent::Rotation)
            .Field("Scale", &PreviousGlobalTransformRuntimeComponent::Scale)
            .Field("TeleportSerial", &PreviousGlobalTransformRuntimeComponent::TeleportSerial)
            .Field("CameraCutSerial", &PreviousGlobalTransformRuntimeComponent::CameraCutSerial)
            .Field("Tick", &PreviousGlobalTransformRuntimeComponent::Tick)
            .Field("Shown", &PreviousGlobalTransformRuntimeComponent::Shown)
            .Build();
    return Description;
}

const core::TypeDescriptor& MeshComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<MeshComponent>(
            "Mesh the entity draws (cooked mesh / glTF prefab key or a built-in engine://primitives/<shape>); a "
            "skinned "
            "model also needs SkinnedMesh"
        )
            .Requires<TransformComponent>()
            .Field("MeshAssetPath", &MeshComponent::MeshAssetPath)
            .Describe(
                "Cooked mesh/model key, .passet path, or built-in engine://primitives/<shape> with <shape> = box, "
                "sphere, plane, capsule, cylinder, cone or ramp"
            )
            .Field("CastShadows", &MeshComponent::CastShadows)
            .Describe("Include the mesh in shadow map depth passes")
            .Build();
    return Description;
}

const core::TypeDescriptor& MaterialOverrideComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<MaterialOverrideComponent>(
            "Per-entity material, tint, UV tiling and shading model of the Mesh (without it: the mesh's own material)"
        )
            .Requires<MeshComponent>()
            .Field("MaterialAssetPath", &MaterialOverrideComponent::MaterialAssetPath)
            .Describe(
                "Optional cooked material key, .passet override, built-in engine://materials/checker (by mesh UV) or "
                "engine://materials/grid (checker by world position, square size kept at any scale; empty = mesh "
                "material; solid for primitives)"
            )
            .Field("TintColor", &MaterialOverrideComponent::TintColor)
            .LinearColor()
            .Describe(
                "Linear RGBA multiplied with the material's own albedo [r, g, b, a]: black stays black, 1 changes "
                "nothing"
            )
            .Field("UvScale", &MaterialOverrideComponent::UvScale)
            .Describe("Texture UV tiling factor [u, v]; for engine://materials/grid, checker squares per meter")
            .Field("ShadingModel", &MaterialOverrideComponent::ShadingModel)
            .Describe("Debug/preview shading override; keep FromMaterial for unified scene materials")
            .Field("ShaderParams", &MaterialOverrideComponent::ShaderParams)
            .Describe("Per-entity custom shader parameters [x, y, z, w] passed to surface shaders")
            .Build();
    return Description;
}

const core::TypeDescriptor& VisibilityComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<VisibilityComponent>(
            "Whether the entity is drawn: Inherited from its parent (without this component), Visible or Hidden"
        )
            .Field("Value", &VisibilityComponent::Value, core::Replicated{})
            .Describe(
                "Inherited follows the ChildOf parent, Visible shows it anyway, Hidden hides it and inheriting "
                "children"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& GlobalVisibilityComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<GlobalVisibilityComponent>(
            "Whether the entity is drawn once its parents' Visibility applies, by World::SyncTransforms (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("Visible", &GlobalVisibilityComponent::Visible)
            .Describe("Drawn (its own Visibility and its parents' allow it)")
            .Build();
    return Description;
}

core::Vec3 EnvironmentComponent::GetWindDirection() const noexcept {
    return glm::angleAxis(core::ToRadians(WindYawDeg).Value, core::Axis::Up) * core::Axis::Forward;
}

const core::TypeDescriptor& EnvironmentComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<EnvironmentComponent>("Split-Sum IBL sky environment and look profiles")
            .Field("SkyZenithColor", &EnvironmentComponent::SkyZenithColor)
            .LinearColor()
            .Describe("Linear HDR sky zenith color [r, g, b]")
            .Field("SkyHorizonColor", &EnvironmentComponent::SkyHorizonColor)
            .LinearColor()
            .Describe("Linear HDR sky horizon color [r, g, b]")
            .Field("GroundColor", &EnvironmentComponent::GroundColor)
            .LinearColor()
            .Describe("Lower hemisphere bounce albedo [r, g, b]")
            .Field("SkyLuminanceNits", &EnvironmentComponent::SkyLuminanceNits)
            .Describe(
                "Sky luminance scale in cd/m2 (nits): brightness of the visible sky and of the ambient (IBL) light it "
                "casts "
                "(clear day sky ~ 28000 at EV100 14.5, night stage ~ 3 at EV100 5)"
            )
            .Field("SkyTexturePath", &EnvironmentComponent::SkyTexturePath)
            .Describe(
                "Cooked HDR panorama (equirectangular .hdr) that replaces the gradient colors as the visible sky and "
                "the ambient (IBL) light; its values are multiplied by SkyLuminanceNits. A sun in it casts no direct "
                "light: aim a DirectionalLight the same way. Empty = gradient"
            )
            .Field("SkyYawDeg", &EnvironmentComponent::SkyYawDeg)
            .Describe("Turns the SkyTexturePath panorama about +Y (positive = left); at 0 its center is toward -Z")
            .SliderRange(-180.0, 180.0)
            .Field("WindSpeedMps", &EnvironmentComponent::WindSpeedMps)
            .Describe(
                "Moves plants whose material has wind_bend or wind_flutter_m: a breeze ~ 3, a storm ~ 20, 0 = still"
            )
            .AtLeast(0.0)
            .Field("WindYawDeg", &EnvironmentComponent::WindYawDeg)
            .Describe(
                "Where the wind blows to, also the wind of the Weather, turned about +Y (positive = left); 0 = toward "
                "-Z"
            )
            .SliderRange(-180.0, 180.0)
            .Field("WindGustStrength", &EnvironmentComponent::WindGustStrength)
            .Describe("How much gusts change the speed, also of the wind of the Weather, as a share of it: 0 = steady")
            .Range(0.0, 1.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& CameraComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<CameraComponent>("A view into the world; the lens is in Projection, Exposure, DepthOfField")
            .Requires<TransformComponent>()
            .Field("IsActive", &CameraComponent::IsActive)
            .Describe("Can be the active camera (the active one is the IsActive camera with the highest Order)")
            .Field("Order", &CameraComponent::Order)
            .Describe("Of the IsActive cameras, the highest Order is the active camera")
            .Field("BlendInSec", &CameraComponent::BlendInSec)
            .Describe(
                "Seconds the view eases from the previous active camera to this one when this one becomes active; 0 "
                "= cut"
            )
            .AtLeast(0.0)
            .Field("CutSerial", &CameraComponent::CutSerial)
            .Transient()
            .Describe("Bump to mark a camera cut: renderer TAA / fog / exposure history resets for the new view")
            .Build();
    return Description;
}

const core::TypeDescriptor& CameraRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<CameraRuntimeComponent>(
            "Whether a sequence shows this camera, and the IsActive it gets back afterwards (runtime only)"
        )
            .Field("TakenBySequence", &CameraRuntimeComponent::TakenBySequence)
            .Field("WasActiveBeforeSequence", &CameraRuntimeComponent::WasActiveBeforeSequence)
            .Build();
    return Description;
}

const core::TypeDescriptor& ProjectionComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ProjectionComponent>("Perspective or orthographic projection of a camera")
            .Requires<CameraComponent>()
            .Field("Kind", &ProjectionComponent::Kind)
            .Describe("Perspective (field of view) or Orthographic (fixed view height, no foreshortening)")
            .Field("FovYDeg", &ProjectionComponent::FovYDeg)
            .Describe(
                "Vertical field of view in degrees (Perspective); a camera rig writes its own fov_deg here every tick"
            )
            .Range(CameraMinFovYDeg.Value, CameraMaxFovYDeg.Value)
            .Step(0.5)
            .Field("OrthographicHeightM", &ProjectionComponent::OrthographicHeightM)
            .Describe("Meters seen from the bottom to the top of the screen (Orthographic)")
            .AtLeast(0.01)
            .Step(0.1)
            .Field("NearPlaneM", &ProjectionComponent::NearPlaneM)
            .Describe("Near clip distance in meters")
            .AtLeast(0.01)
            .Step(0.01)
            .Field("FarPlaneM", &ProjectionComponent::FarPlaneM)
            .Describe("Far clip distance in meters")
            .AtLeast(0.0001)
            .Step(1.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& ExposureComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ExposureComponent>("Physical exposure of a camera")
            .Requires<CameraComponent>()
            .Field("Ev100", &ExposureComponent::Ev100)
            .Describe(
                "Camera exposure as EV100: higher = darker image (sunny day ~ 14.5, office ~ 8, night stage ~ 5). "
                "Light values are physical; brighten or darken the whole image here, not on the lights"
            )
            .Range(-10.0, 30.0)
            .SliderRange(-6.0, 20.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& DepthOfFieldComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DepthOfFieldComponent>(
            "Bokeh depth of field of a camera (on while present) and its thin-lens focus"
        )
            .Requires<CameraComponent>()
            .Field("FocusDistanceM", &DepthOfFieldComponent::FocusDistanceM)
            .Describe("Focus distance along the view axis in meters while no FocusTarget is set or found")
            .AtLeast(0.05)
            .Step(0.05)
            .Field("ApertureFStop", &DepthOfFieldComponent::ApertureFStop)
            .Describe("Lens aperture f-number (smaller = shallower depth of field)")
            .Range(0.5, 64.0)
            .SliderRange(0.5, 22.0)
            .Step(0.1)
            .Field("SensorHeightMm", &DepthOfFieldComponent::SensorHeightMm)
            .Describe("Sensor height in millimeters (24 = full frame)")
            .Range(4.0, 100.0)
            .Step(0.5)
            .Field("FocusTarget", &DepthOfFieldComponent::FocusTarget)
            .Describe("Entity kept in focus (humanoids: face center); unset = FocusDistanceM")
            .Field("FocusSmoothingPerSec", &DepthOfFieldComponent::FocusSmoothingPerSec)
            .Describe("Exponential focus-pull rate in 1/s (0 = snap each frame; ~4..10 = cinematic rack focus)")
            .AtLeast(0.0)
            .Step(0.1)
            .Build();
    return Description;
}

const core::TypeDescriptor& DepthOfFieldRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DepthOfFieldRuntimeComponent>(
            "Focus distance render_extract.camera_focus feeds the renderer (runtime only)"
        )
            .Field("FocusDistanceM", &DepthOfFieldRuntimeComponent::FocusDistanceM)
            .Field("CutSerial", &DepthOfFieldRuntimeComponent::CutSerial)
            .Build();
    return Description;
}

const core::TypeDescriptor& FreeFlyCameraComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<FreeFlyCameraComponent>(
            "Moved by the free-fly controls (right mouse + WASD) while it is the active camera"
        )
            .Requires<CameraComponent>()
            .Field("MoveSpeedMps", &FreeFlyCameraComponent::MoveSpeedMps)
            .Describe("Flying speed in m/s")
            .AtLeast(0.0)
            .Field("SprintMultiplier", &FreeFlyCameraComponent::SprintMultiplier)
            .Describe("Speed multiplier while sprint is held")
            .AtLeast(0.0)
            .Field("LookTurnPerPixelRad", &FreeFlyCameraComponent::LookTurnPerPixelRad)
            .Describe("Turn in radians per pixel of mouse movement")
            .AtLeast(0.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& DirectionalLightComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DirectionalLightComponent>(
            "Scene directional sun light, shining along its entity's forward (-Z of its Transform rotation)"
        )
            .Requires<TransformComponent>()
            .Field("Color", &DirectionalLightComponent::Color)
            .LinearColor()
            .Describe("RGB light color")
            .AtLeast(0.0)
            .Field("IlluminanceLux", &DirectionalLightComponent::IlluminanceLux)
            .Describe(
                "Illuminance in lux on a surface facing the light (direct sun ~ 100000, overcast ~ 1000, "
                "full moon ~ 0.3)"
            )
            .AtLeast(0.0)
            .Step(100.0)
            .Field("ShadowMaxDistanceM", &DirectionalLightComponent::ShadowMaxDistanceM)
            .Describe("Maximum view distance covered by CSM cascades in meters")
            .AtLeast(0.0)
            .Step(1.0)
            .SliderRange(0.0, 200.0)
            .Field("ShadowNormalBiasM", &DirectionalLightComponent::ShadowNormalBiasM)
            .Describe("World-space surface normal shadow bias in meters")
            .Advanced()
            .Field("ShadowCascadeCount", &DirectionalLightComponent::ShadowCascadeCount)
            .Describe("Active CSM cascade count (1..4)")
            .Range(1.0, 4.0)
            .Advanced()
            .Field("ContactShadowLengthM", &DirectionalLightComponent::ContactShadowLengthM)
            .Describe(
                "Screen-space contact shadow ray length in meters toward the sun (0 = off, 0.1..0.2 typical for "
                "characters)"
            )
            .AtLeast(0.0)
            .Step(0.01)
            .Advanced()
            .Build();
    return Description;
}

const core::TypeDescriptor& DirectionalLightRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DirectionalLightRuntimeComponent>(
            "Color and rotation a timeline keys on the light this tick (runtime only)"
        )
            .Field("ColorKeyed", &DirectionalLightRuntimeComponent::ColorKeyed)
            .Field("Color", &DirectionalLightRuntimeComponent::Color)
            .Field("RotationKeyed", &DirectionalLightRuntimeComponent::RotationKeyed)
            .Field("Rotation", &DirectionalLightRuntimeComponent::Rotation)
            .Build();
    return Description;
}

const core::TypeDescriptor& PointLightComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<PointLightComponent>("Omnidirectional local light at the entity position")
            .Requires<TransformComponent>()
            .Field("Color", &PointLightComponent::Color)
            .LinearColor()
            .Describe("RGB light color")
            .AtLeast(0.0)
            .Field("IntensityLm", &PointLightComponent::IntensityLm)
            .Describe("Luminous power in lumens, emitted in all directions (60 W bulb ~ 800, stage wash ~ 1000)")
            .AtLeast(0.0)
            .Step(10.0)
            .Field("RangeM", &PointLightComponent::RangeM)
            .Describe("Distance in meters where the light fades to zero")
            .AtLeast(0.0)
            .Step(0.1)
            .Field("CastShadows", &PointLightComponent::CastShadows)
            .Describe("Render six cube face shadow map tiles for this light")
            .Field("VolumetricScale", &PointLightComponent::VolumetricScale)
            .Describe("Multiplier for volumetric scattering (0 = no beam)")
            .AtLeast(0.0)
            .Step(0.05)
            .Field("SourceMesh", &PointLightComponent::SourceMesh)
            .Describe(
                "Entity whose glowing mesh this light comes out of (bulb, sign): its glow follows the lumens and the "
                "color, and the light is counted once"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& RectLightComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<RectLightComponent>("Glowing rectangle centered on the entity, facing local -Z")
            .Requires<TransformComponent>()
            .Field("Color", &RectLightComponent::Color)
            .LinearColor()
            .Describe("RGB light color")
            .AtLeast(0.0)
            .Field("IntensityLm", &RectLightComponent::IntensityLm)
            .Describe("Luminous power in lumens of all lit sides together; the size never changes it")
            .AtLeast(0.0)
            .Step(10.0)
            .Field("SizeM", &RectLightComponent::SizeM)
            .Describe("Width (local X) and height (local Y) in meters, times the entity's scale")
            .AtLeast(0.0)
            .Step(0.05)
            .Field("TwoSided", &RectLightComponent::TwoSided)
            .Describe("Also shine toward local +Z, with half of the lumens on each side")
            .Field("RangeM", &RectLightComponent::RangeM)
            .Describe("Distance in meters where the light fades to zero")
            .AtLeast(0.0)
            .Step(0.1)
            .Field("CastShadows", &RectLightComponent::CastShadows)
            .Describe("Render six cube face shadow map tiles from the center of the rectangle")
            .Field("VolumetricScale", &RectLightComponent::VolumetricScale)
            .Describe("Multiplier for volumetric scattering (0 = none)")
            .AtLeast(0.0)
            .Step(0.05)
            .Field("SourceMesh", &RectLightComponent::SourceMesh)
            .Describe(
                "Entity whose glowing mesh this light comes out of (bulb, sign): its glow follows the lumens and the "
                "color, and the light is counted once"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& ReflectionProbeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ReflectionProbeComponent>(
            "Axis-aligned box that lights its inside with cubemaps captured at the entity position"
        )
            .Requires<TransformComponent>()
            .Field("HalfExtentsM", &ReflectionProbeComponent::HalfExtentsM)
            .Describe("Half size of the influence box in meters (world axes; rotation and scale are ignored)")
            .AtLeast(0.0)
            .Step(0.1)
            .Field("BlendDistanceM", &ReflectionProbeComponent::BlendDistanceM)
            .Describe("Distance inside the box faces over which the probe fades into the sky light or a larger probe")
            .AtLeast(0.0)
            .Step(0.05)
            .Field("RecaptureSerial", &ReflectionProbeComponent::RecaptureSerial)
            .Transient()
            .Describe("A change forces a recapture")
            .Build();
    return Description;
}

const core::TypeDescriptor& GiVolumeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<GiVolumeComponent>(
            "Axis-aligned box of realtime GI probes that light its inside with bounced light (needs GPU ray tracing)"
        )
            .Requires<TransformComponent>()
            .Field("HalfExtentsM", &GiVolumeComponent::HalfExtentsM)
            .Describe("Half size of the probe box in meters (world axes; rotation and scale are ignored)")
            .AtLeast(0.0)
            .Step(0.1)
            .Field("ProbeSpacingM", &GiVolumeComponent::ProbeSpacingM)
            .Describe("Distance between neighboring probes in meters (smaller = finer light, more probes to update)")
            .AtLeast(0.1)
            .Step(0.05)
            .Build();
    return Description;
}

const core::TypeDescriptor& DecalComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<DecalComponent>(
            "Texture projected along the entity's forward (local -Z) onto the surfaces inside a box"
        )
            .Requires<TransformComponent>()
            .Field("BaseColorTexturePath", &DecalComponent::BaseColorTexturePath)
            .Describe(
                "Cooked texture key whose color replaces the surface's base color where its alpha covers, image top "
                "toward local +Y, e.g. engine://decals/painted_arrow.png"
            )
            .Field("Color", &DecalComponent::Color)
            .LinearColor()
            .Describe("RGB tint multiplying the texture")
            .AtLeast(0.0)
            .Field("Opacity", &DecalComponent::Opacity)
            .Describe("How much of the texture's coverage replaces the surface (0 = invisible)")
            .Range(0.0, 1.0)
            .Step(0.05)
            .Field("Roughness", &DecalComponent::Roughness)
            .Describe("Roughness the covered surface moves toward by RoughnessBlend")
            .Range(0.0, 1.0)
            .Step(0.05)
            .Field("RoughnessBlend", &DecalComponent::RoughnessBlend)
            .Describe("How far the covered surface's roughness moves toward Roughness (0 = keeps its own)")
            .Range(0.0, 1.0)
            .Step(0.05)
            .Field("WetnessRatio", &DecalComponent::WetnessRatio)
            .Describe(
                "How wet the texture's coverage makes the surface: damp ground darkens first, then turns glossy, and "
                "1 is standing water. Set Opacity to 0 for clear water"
            )
            .Range(0.0, 1.0)
            .Step(0.05)
            .Field("SizeM", &DecalComponent::SizeM)
            .Describe(
                "Box size in meters: width (local X), height (local Y) and projection depth (local Z), centered "
                "on the entity"
            )
            .AtLeast(0.0)
            .Step(0.05)
            .Field("FadeStartAngleDeg", &DecalComponent::FadeStartAngleDeg)
            .Describe(
                "Angle in degrees between a surface's normal and the way back toward the decal where the decal "
                "starts to fade"
            )
            .Range(0.0, 90.0)
            .Step(1.0)
            .Field("FadeEndAngleDeg", &DecalComponent::FadeEndAngleDeg)
            .Describe("Angle in degrees past which surfaces get none of the decal")
            .Range(0.0, 90.0)
            .Step(1.0)
            .Field("SortOrder", &DecalComponent::SortOrder)
            .Describe("Decals with a higher order lie on top of overlapping ones")
            .Build();
    return Description;
}

const core::TypeDescriptor& SpotLightComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SpotLightComponent>("Cone light shining along the entity's forward (local -Z)")
            .Requires<TransformComponent>()
            .Field("Color", &SpotLightComponent::Color)
            .LinearColor()
            .Describe("RGB light color")
            .AtLeast(0.0)
            .Field("IntensityLm", &SpotLightComponent::IntensityLm)
            .Describe(
                "Lumens of an equivalent point light (cone angles do not change brightness, as in Unreal and "
                "Bevy); a fixture's datasheet lumens convert with SpotLumensFromFixtureLumens"
            )
            .AtLeast(0.0)
            .Step(10.0)
            .Field("RangeM", &SpotLightComponent::RangeM)
            .Describe("Distance in meters where the light fades to zero")
            .AtLeast(0.0)
            .Step(0.1)
            .Field("InnerConeDeg", &SpotLightComponent::InnerConeDeg)
            .Describe("Half-angle in degrees with full intensity")
            .Range(0.0, 90.0)
            .Step(0.5)
            .Field("OuterConeDeg", &SpotLightComponent::OuterConeDeg)
            .Describe("Half-angle in degrees where the cone fades to zero")
            .Range(0.0, 90.0)
            .Step(0.5)
            .Field("CastShadows", &SpotLightComponent::CastShadows)
            .Describe("Render a shadow map tile for this light")
            .Field("VolumetricScale", &SpotLightComponent::VolumetricScale)
            .Describe("Multiplier for volumetric scattering (0 = no beam)")
            .AtLeast(0.0)
            .Step(0.05)
            .Field("ToonKeyLight", &SpotLightComponent::ToonKeyLight)
            .Describe("Toon characters use this light instead of the sun as their key light")
            .Field("CookieTexturePath", &SpotLightComponent::CookieTexturePath)
            .Describe(
                "Cooked texture key of a light cookie projected along the cone (fitted around the outer cone, top "
                "toward the light's local +Y), tinting the light by its color, "
                "e.g. engine://lights/cookies/flashlight.png (empty = none)"
            )
            .Field("IesProfilePath", &SpotLightComponent::IesProfilePath)
            .Describe(
                "Cooked key of an IES light profile scaling the light's brightness per direction (its brightest "
                "direction at full intensity), e.g. engine://lights/ies/downlight.ies (empty = none)"
            )
            .Field("SourceMesh", &SpotLightComponent::SourceMesh)
            .Describe(
                "Entity whose glowing mesh this light comes out of (bulb, sign): its glow follows the lumens and the "
                "color, and the light is counted once"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& LightFlickerComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<LightFlickerComponent>(
            "Makes this entity's light flicker like a flame; only what is drawn changes, not the light's "
            "values"
        )
            .Requires<TransformComponent>()
            .Field("BrightnessSwingRatio", &LightFlickerComponent::BrightnessSwingRatio)
            .Describe("How far the brightness swings to either side, as a share of it")
            .Range(0.0, 1.0)
            .Step(0.05)
            .Field("SpeedHz", &LightFlickerComponent::SpeedHz)
            .Describe("Slowest swings per second; faster, weaker ones ride on top")
            .AtLeast(0.0)
            .Step(0.1)
            .Field("SwayM", &LightFlickerComponent::SwayM)
            .Describe("How far the light wanders from its place in meters, which makes shadows dance")
            .AtLeast(0.0)
            .Step(0.005)
            .Build();
    return Description;
}

const core::TypeDescriptor& SequencePlayRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SequencePlayRequest>(
            "Moves a sequence player to a time and plays from there (Paused: holds there); no time: pauses or resumes "
            "in place"
        )
            .Field("Target", &SequencePlayRequest::Target)
            .Describe("Entity with a SequencePlayer")
            .Field("TimeSec", &SequencePlayRequest::TimeSec)
            .Describe("Sequence time to start from; empty keeps the player's time")
            .AtLeast(0.0)
            .Field("Paused", &SequencePlayRequest::Paused)
            .Describe("Hold at TimeSec instead of playing")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SequenceFinishedMessage::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SequenceFinishedMessage>("A playing sequence reached its end")
            .Field("Player", &SequenceFinishedMessage::Player)
            .Describe("Entity with the SequencePlayer")
            .Field("Sequence", &SequenceFinishedMessage::Sequence)
            .Describe("The .sequence.json it played")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SoundPlayRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<SoundPlayRequest>("Plays a sound once at an entity, or in 2D")
            .Field("Cue", &SoundPlayRequest::Cue)
            .Describe("Sound cue")
            .Field("Emitter", &SoundPlayRequest::Emitter)
            .Describe("Entity it plays at and follows")
            .Field("Spatial", &SoundPlayRequest::Spatial)
            .Describe("False: 2D, no emitter")
            .Field("VolumeDb", &SoundPlayRequest::VolumeDb)
            .Describe("Added to the cue's volume_db, such as louder for a harder hit; 0 plays the cue as it is")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& AmbientSoundComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<AmbientSoundComponent>(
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

const core::TypeDescriptor& AmbientSoundRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<AmbientSoundRuntimeComponent>("When an ambient sound plays next (runtime only)")
            .Field("WaitSec", &AmbientSoundRuntimeComponent::WaitSec)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ReverbZoneComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ReverbZoneComponent>("A room's reverb, heard while the active camera is inside its box")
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
            "Plays a sound cue at an animated entity on each Footstep notify of its animation"
        )
            .Field("Cue", &FootstepSoundComponent::Cue)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SequencePlayerComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SequencePlayerComponent>(
            "Plays a .sequence.json (cutscene, staged performance) on the scene entities its tracks are linked to; "
            "camera keys and clips are placed from this entity's position and rotation"
        )
            .Requires<TransformComponent>()
            .Field("Sequence", &SequencePlayerComponent::Sequence)
            .Describe("The .sequence.json file, e.g. game://sequences/intro.sequence.json")
            .Field("Bindings", &SequencePlayerComponent::Bindings)
            .Describe("Track name -> the entity that track moves, e.g. Camera -> CutsceneCamera")
            .Field("PlayOnStart", &SequencePlayerComponent::PlayOnStart)
            .Describe("Starts playing by itself; otherwise a SequencePlayRequest starts it")
            .Build();
    return Description;
}

const core::TypeDescriptor& SequencePlayerRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<SequencePlayerRuntimeComponent>(
            "Play state, time, length and load state runtime.sequences computed (runtime only)"
        )
            .Field("Sequence", &SequencePlayerRuntimeComponent::Sequence)
            .Field("Playing", &SequencePlayerRuntimeComponent::Playing)
            .Field("Started", &SequencePlayerRuntimeComponent::Started)
            .Field("AtEnd", &SequencePlayerRuntimeComponent::AtEnd)
            .Field("TimeSec", &SequencePlayerRuntimeComponent::TimeSec)
            .Field("DurationSec", &SequencePlayerRuntimeComponent::DurationSec)
            .Field("ExactTimeSec", &SequencePlayerRuntimeComponent::ExactTimeSec)
            .Field("CutCount", &SequencePlayerRuntimeComponent::CutCount)
            .Field("SeekCount", &SequencePlayerRuntimeComponent::SeekCount)
            .Field("ClipsReady", &SequencePlayerRuntimeComponent::ClipsReady)
            .Field("ClipsLoading", &SequencePlayerRuntimeComponent::ClipsLoading)
            .Field("AudioReady", &SequencePlayerRuntimeComponent::AudioReady)
            .Build();
    return Description;
}

const core::TypeDescriptor& ParticleEffectComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ParticleEffectComponent>(
            "Particle effect file played along the entity's forward (local -Z): continuous emission while visible and "
            "bursts requested by game code. Particles are visual only and are not entities"
        )
            .Requires<TransformComponent>()
            .Field("EffectPath", &ParticleEffectComponent::EffectPath)
            .Describe("Content path of the .particle.json effect file")
            .Field("Playback", &ParticleEffectComponent::Playback)
            .Describe(
                "Continuous: emits while visible. Once: plays the effect once (a burst, then each emitter's duration) "
                "and despawns the entity. Repeat: plays it once, then again after its last particle has died"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& ParticleEffectRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ParticleEffectRuntimeComponent>(
            "Fixed-tick time a Once or Repeat particle effect has played (written by render_extract.particles_step)"
        )
            .Field("PlayedSec", &ParticleEffectRuntimeComponent::PlayedSec)
            .Describe("Seconds the effect has played")
            .Build();
    return Description;
}

const core::TypeDescriptor& ParticleBurstRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ParticleBurstRequest>("One burst of every emitter of the ParticleEffect on an entity")
            .Field("Effect", &ParticleBurstRequest::Effect)
            .Describe("Entity with a ParticleEffect")
            .Build();
    return Description;
}

}  // namespace plana::world
