//! The components, requests and messages of the world module.

use std::collections::BTreeMap;

use crate::entity::EntityRef;
use crate::prefab::Prefab;
use crate::skinning::SkinningPalette;
use crate::world::{Message, Request, World, WorldKey};
use crate::{Component, NamedEnum, Reflect, write_key};
use plana_core::angle::{Degrees, Radians};
use plana_core::asset_path::{
    LightProfilePath, MaterialPath, MeshPath, ParticleEffectPath, SequencePath, SoundCuePath,
    TexturePath,
};
use plana_core::math::{self, DVec3, Mat3, Quat, Vec2, Vec3, Vec4, WorldPosition};
pub use plana_core::particle_playback::ParticlePlayback;
use plana_core::string_id::StringId;

write_key! {
    /// Each is for the module of its name; the others leave it alone.
    pub AnimationKey;
    pub GameplayKey;
    pub NetKey;
    pub RenderExtractKey;
    pub RuntimeKey;
}
pub const ANIMATION_WRITE: AnimationKey = AnimationKey(());
pub const GAMEPLAY_WRITE: GameplayKey = GameplayKey(());
pub const NET_WRITE: NetKey = NetKey(());
pub const RENDER_EXTRACT_WRITE: RenderExtractKey = RenderExtractKey(());
pub const RUNTIME_WRITE: RuntimeKey = RuntimeKey(());

pub const CAMERA_MIN_FOV_Y: Degrees = Degrees(5.0);
pub const CAMERA_MAX_FOV_Y: Degrees = Degrees(150.0);

pub(crate) fn register_world_components(world: &mut World) {
    world.register::<Name>();
    world.register::<Tag>();
    world.register::<Transform>();
    world.register::<GlobalTransform>();
    world.register::<PreviousGlobalTransformRuntime>();
    world.register::<ChildOf>();
    world.register::<BoneSocket>();
    world.register::<BoneSocketRuntime>();
    world.register::<FollowLag>();
    world.register::<FollowLagRuntime>();
    world.register::<Mesh>();
    world.register::<MaterialOverride>();
    world.register::<Visibility>();
    world.register::<GlobalVisibility>();
    world.register::<Environment>();
    world.register::<Camera>();
    world.register::<CameraRuntime>();
    world.register::<Projection>();
    world.register::<Exposure>();
    world.register::<DepthOfField>();
    world.register::<DepthOfFieldRuntime>();
    world.register::<FreeFlyCamera>();
    world.register::<DirectionalLight>();
    world.register::<DirectionalLightRuntime>();
    world.register::<PointLight>();
    world.register::<SpotLight>();
    world.register::<LightFlicker>();
    world.register::<RectLight>();
    world.register::<Decal>();
    world.register::<SequencePlayer>();
    world.register::<FootstepSound>();
    world.register::<ReverbZone>();
    world.register::<AmbientSound>();
    world.register::<AmbientSoundRuntime>();
    world.register::<ParticleEffect>();
    world.register::<ParticleEffectRuntime>();
    world.register::<SequencePlayerRuntime>();
    world.register::<ReflectionProbe>();
    world.register::<GiVolume>();
    world.register::<Prefab>();
    world.register::<RuntimeSpawned>();
    world.register::<Replicated>();
    world.register_request::<SequencePlayRequest>();
    world.register_request::<SoundPlayRequest>();
    world.register_request::<ParticleBurstRequest>();
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum ShadingModelOverride {
    #[default]
    FromMaterial,
    LitPbr,
    Unlit,
    Toon,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum VisibilityMode {
    #[default]
    Inherited,
    Visible,
    Hidden,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum ProjectionKind {
    #[default]
    Perspective,
    Orthographic,
}

/// Human/agent-readable entity name
#[derive(Clone, Debug, Reflect, Component)]
pub struct Name {
    /// Entity display or lookup name
    pub name: String,
}

/// Grouping word for people and agents; game systems cannot read it
#[derive(Clone, Debug, Reflect, Component)]
#[component(authoring_only)]
pub struct Tag {
    /// Category such as Environment or Lighting
    pub tag: String,
}

/// Placement relative to the ChildOf parent, or world placement without one: 64-bit position,
/// orientation and scale. The world pose is GlobalTransform
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(by_value)]
pub struct Transform {
    /// [x, y, z] in meters (float64), in the parent's space when the entity has a ChildOf parent
    #[field(replicated(owner, precision = 0.001))]
    pub position: WorldPosition,
    /// Degrees [pitch, yaw, roll] (applied yaw, then pitch, then roll), relative to the ChildOf parent when it has
    /// one
    #[field(replicated(owner, precision = 0.0002))]
    pub rotation: Quat,
    /// Non-uniform scale [x, y, z], multiplied by the ChildOf parent's when it has one
    #[field(default = Vec3::splat(1.0), replicated(precision = 0.001))]
    pub scale: Vec3,
    /// Bump to mark a jump (respawn, teleport): frames drawn between ticks show the new place at once, and a kinematic
    /// body is put there instead of pushing what lies between
    #[field(transient, replicated(owner))]
    pub teleport_serial: u32,
}

/// World pose computed from Transform and its parents by World::SyncTransforms (runtime only, read-only)
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(key = WorldKey, runtime_only, by_value)]
pub struct GlobalTransform {
    /// World [x, y, z] in meters (float64)
    pub position: WorldPosition,
    /// World rotation, degrees [pitch, yaw, roll]
    pub rotation: Quat,
    /// World scale [x, y, z] (per-axis product with the parents')
    #[field(default = Vec3::splat(1.0))]
    pub scale: Vec3,
    /// Sum of the Transform TeleportSerial of the entity and its parents
    pub teleport_serial: u32,
}

/// GlobalTransform when the latest tick started; frames between ticks blend from it (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = RuntimeKey, runtime_of = GlobalTransform)]
pub struct PreviousGlobalTransformRuntime {
    pub position: WorldPosition,
    pub rotation: Quat,
    #[field(default = Vec3::splat(1.0))]
    pub scale: Vec3,
    pub teleport_serial: u32,
    pub camera_cut_serial: u32,
    /// False until the entity's first tick starts
    pub is_recorded: bool,
    #[field(default = true)]
    pub shown: bool,
    #[field(skip)]
    pub skinning_matrices: SkinningPalette,
}

/// The entity's parent: its Transform is relative to the parent, and despawning the parent despawns it
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(by_value, only_by_commands)]
pub struct ChildOf {
    /// Parent entity UUID
    #[field(replicated)]
    pub parent: Option<EntityRef>,
}

/// Hangs this child on a bone socket (or joint) of its ChildOf parent; its Transform is the offset from it
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(ChildOf, Transform))]
pub struct BoneSocket {
    /// Avatar socket of the parent (RightHandSocket, LeftHandSocket, BackSocket, HeadSocket) or joint name
    #[field(replicated)]
    pub socket_name: Option<StringId>,
}

/// Where the BoneSocket's bone is this tick in the parent's own space (runtime only, written by animation)
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(key = AnimationKey, runtime_of = BoneSocket, by_value)]
pub struct BoneSocketRuntime {
    pub found: bool,
    pub offset_m: Vec3,
    pub rotation: Quat,
    #[field(default = Vec3::splat(1.0))]
    pub scale: Vec3,
}

/// Lets an entity trail softly behind what it follows: a child its ChildOf parent, a ThirdPersonCamera or
/// FixedAngleCamera its target. Only the position trails, turning is never delayed; a teleport, a camera cut or
/// something new to follow starts without a lag
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct FollowLag {
    /// How fast it catches up; at a steady speed it trails by about speed / rate, so 5 m/s at 10 is 0.5 m
    #[field(default = 10.0, at_least = 0.1)]
    pub catch_up_rate_per_sec: f32,
    /// It never trails by more than this, however fast the followed entity moves
    #[field(default = 1.0, at_least = 0.0)]
    pub max_distance_m: f32,
}

/// How far a FollowLag trails, now and one tick ago (runtime only)
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = FollowLag, by_value)]
pub struct FollowLagRuntime {
    pub behind_m: Vec3,
    pub previous_behind_m: Vec3,
    pub followed: Option<EntityRef>,
    /// Where the entity would be without the lag
    pub followed_point: WorldPosition,
    /// Sum of the teleport and camera cut serials; the lag starts over when it changes
    pub cut_serial: u32,
    pub follows_nothing: bool,
}

/// Mesh the entity draws (cooked mesh / glTF prefab key or a built-in engine://primitives/<shape>); a skinned model
/// also needs SkinnedMesh
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct Mesh {
    /// Cooked mesh/model key, .passet path, or built-in engine://primitives/<shape> with <shape> = box, sphere,
    /// plane, capsule, cylinder, cone or ramp
    pub mesh_asset_path: Option<MeshPath>,
    /// Include the mesh in shadow map depth passes
    #[field(default = true)]
    pub cast_shadows: bool,
}

/// Per-entity material, tint, UV tiling and shading model of the Mesh (without it: the mesh's own material)
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Mesh))]
pub struct MaterialOverride {
    /// Optional cooked material key, .passet override, built-in engine://materials/checker (by mesh UV) or
    /// engine://materials/grid (checker by world position, square size kept at any scale; empty = mesh material;
    /// solid for primitives)
    pub material_asset_path: Option<MaterialPath>,
    /// Linear RGBA multiplied with the material's own albedo [r, g, b, a]: black stays black, 1 changes nothing
    #[field(default = Vec4::splat(1.0), linear_color)]
    pub tint_color: Vec4,
    /// Texture UV tiling factor [u, v]; for engine://materials/grid, checker squares per meter
    #[field(default = Vec2::splat(1.0))]
    pub uv_scale: Vec2,
    /// Debug/preview shading override; keep FromMaterial for unified scene materials
    #[field(default = ShadingModelOverride::FromMaterial)]
    pub shading_model: ShadingModelOverride,
    /// Per-entity custom shader parameters [x, y, z, w] passed to surface shaders
    pub shader_params: Vec4,
}

/// Whether the entity is drawn: Inherited from its parent (without this component), Visible or Hidden
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(by_value)]
pub struct Visibility {
    /// Inherited follows the ChildOf parent, Visible shows it anyway, Hidden hides it and inheriting children
    #[field(default = VisibilityMode::Inherited, replicated)]
    pub value: VisibilityMode,
}

/// Whether the entity is drawn once its parents' Visibility applies, by World::SyncTransforms (runtime only)
#[derive(Clone, Debug, PartialEq, Reflect, Component)]
#[component(key = WorldKey, runtime_only, by_value)]
pub struct GlobalVisibility {
    /// Drawn (its own Visibility and its parents' allow it)
    #[field(default = true)]
    pub visible: bool,
}

/// Split-Sum IBL sky environment and look profiles
#[derive(Clone, Debug, Reflect, Component)]
pub struct Environment {
    /// Linear HDR sky zenith color [r, g, b]
    #[field(default = Vec3::new(0.10, 0.27, 0.68), linear_color)]
    pub sky_zenith_color: Vec3,
    /// Linear HDR sky horizon color [r, g, b]
    #[field(default = Vec3::new(0.58, 0.74, 0.94), linear_color)]
    pub sky_horizon_color: Vec3,
    /// Lower hemisphere bounce albedo [r, g, b]
    #[field(default = Vec3::new(0.14, 0.13, 0.12), linear_color)]
    pub ground_color: Vec3,
    /// Sky luminance scale in cd/m2 (nits): brightness of the visible sky and of the ambient (IBL) light it casts
    /// (clear day sky ~ 28000 at EV100 14.5, night stage ~ 3 at EV100 5)
    #[field(default = 28000.0)]
    pub sky_luminance_nits: f32,
    /// Cooked HDR panorama (equirectangular .hdr) that replaces the gradient colors as the visible sky and the
    /// ambient (IBL) light; its values are multiplied by sky_luminance_nits. A sun in it casts no direct light: aim a
    /// DirectionalLight the same way. Empty = gradient
    pub sky_texture_path: Option<TexturePath>,
    /// Turns the sky_texture_path panorama about +Y (positive = left); at 0 its center is toward -Z
    #[field(slider(-180.0, 180.0))]
    pub sky_yaw_deg: Degrees,
    /// Moves plants whose material has wind_bend or wind_flutter_m: a breeze ~ 3, a storm ~ 20, 0 = still
    #[field(default = 3.0, at_least = 0.0)]
    pub wind_speed_mps: f32,
    /// Where the wind blows to, also the wind of the Weather, turned about +Y (positive = left); 0 = toward -Z
    #[field(slider(-180.0, 180.0))]
    pub wind_yaw_deg: Degrees,
    /// How much gusts change the speed, also of the wind of the Weather, as a share of it: 0 = steady
    #[field(default = 0.6, range(0.0, 1.0))]
    pub wind_gust_strength: f32,
}

/// A view into the world; the lens is in Projection, Exposure, DepthOfField
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct Camera {
    /// Can be the active camera (the active one is the is_active camera with the highest Order)
    #[field(default = true)]
    pub is_active: bool,
    /// Of the is_active cameras, the highest Order is the active camera
    pub order: i32,
    /// Seconds the view eases from the previous active camera to this one when this one becomes active; 0 = cut
    #[field(at_least = 0.0)]
    pub blend_in_sec: f32,
    /// Bump to mark a camera cut: renderer TAA / fog / exposure history resets for the new view
    #[field(transient)]
    pub cut_serial: u32,
}

/// What a camera gets back when no sequence shows it any more
#[derive(Clone, Debug, Reflect)]
pub struct CameraBeforeSequence {
    pub is_active: bool,
    pub place: Transform,
    pub projection: Option<Projection>,
}

/// Whether a sequence shows this camera (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = RuntimeKey, runtime_of = Camera)]
pub struct CameraRuntime {
    /// Set while a sequence moves the camera, so its rig does not.
    pub before_sequence: Option<CameraBeforeSequence>,
}

/// Perspective or orthographic projection of a camera
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct Projection {
    /// Perspective (field of view) or Orthographic (fixed view height, no foreshortening)
    #[field(default = ProjectionKind::Perspective)]
    pub kind: ProjectionKind,
    /// Vertical field of view in degrees (Perspective); a camera rig writes its own fov_deg here every tick
    #[field(default = Degrees(55.0), range(CAMERA_MIN_FOV_Y.0, CAMERA_MAX_FOV_Y.0), step = 0.5)]
    pub fov_y_deg: Degrees,
    /// Meters seen from the bottom to the top of the screen (Orthographic)
    #[field(default = 10.0, at_least = 0.01, step = 0.1)]
    pub orthographic_height_m: f32,
    /// Near clip distance in meters
    #[field(default = 0.1, at_least = 0.01, step = 0.01)]
    pub near_plane_m: f32,
    /// Far clip distance in meters
    #[field(default = 2000.0, at_least = 0.0001, step = 1.0)]
    pub far_plane_m: f32,
}

/// Physical exposure of a camera
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct Exposure {
    /// Camera exposure as EV100: higher = darker image (sunny day ~ 14.5, office ~ 8, night stage ~ 5). Light values
    /// are physical; brighten or darken the whole image here, not on the lights
    #[field(default = 14.5, range(-10.0, 30.0), slider(-6.0, 20.0))]
    pub ev100: f32,
}

/// Bokeh depth of field of a camera (on while present) and its thin-lens focus
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct DepthOfField {
    /// Focus distance along the view axis in meters while no focus_target is set or found
    #[field(default = 2.0, at_least = 0.05, step = 0.05)]
    pub focus_distance_m: f32,
    /// Lens aperture f-number (smaller = shallower depth of field)
    #[field(default = 2.0, range(0.5, 64.0), slider(0.5, 22.0), step = 0.1)]
    pub aperture_f_stop: f32,
    /// Sensor height in millimeters (24 = full frame)
    #[field(default = 24.0, range(4.0, 100.0), step = 0.5)]
    pub sensor_height_mm: f32,
    /// Entity kept in focus (humanoids: face center); unset = focus_distance_m
    pub focus_target: Option<EntityRef>,
    /// Exponential focus-pull rate in 1/s (0 = snap each frame; ~4..10 = cinematic rack focus)
    #[field(at_least = 0.0, step = 0.1)]
    pub focus_smoothing_per_sec: f32,
}

/// Focus distance render_extract.camera_focus feeds the renderer (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = RenderExtractKey, runtime_of = DepthOfField)]
pub struct DepthOfFieldRuntime {
    pub focus_distance_m: f32,
    pub cut_serial: u32,
}

/// Moved by the free-fly controls (right mouse + WASD) while it is the active camera
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Camera))]
pub struct FreeFlyCamera {
    /// Flying speed in m/s
    #[field(default = 8.0, at_least = 0.0)]
    pub move_speed_mps: f32,
    /// Speed multiplier while sprint is held
    #[field(default = 2.5, at_least = 0.0)]
    pub sprint_multiplier: f32,
    /// Turn in radians per pixel of mouse movement
    #[field(default = 0.0025, at_least = 0.0)]
    pub look_turn_per_pixel_rad: f32,
}

/// Scene directional sun light, shining along its entity's forward (-Z of its Transform rotation)
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct DirectionalLight {
    /// RGB light color
    #[field(default = Vec3::new(1.0, 0.97, 0.92), linear_color, at_least = 0.0)]
    pub color: Vec3,
    /// Illuminance in lux on a surface facing the light (direct sun ~ 100000, overcast ~ 1000, full moon ~ 0.3)
    #[field(default = 100_000.0, at_least = 0.0, step = 100.0)]
    pub illuminance_lux: f32,
    /// Maximum view distance covered by CSM cascades in meters
    #[field(default = 85.0, at_least = 0.0, step = 1.0, slider(0.0, 200.0))]
    pub shadow_max_distance_m: f32,
    /// World-space surface normal shadow bias in meters
    #[field(default = 0.025, advanced)]
    pub shadow_normal_bias_m: f32,
    /// Active CSM cascade count (1..4)
    #[field(default = 4, range(1.0, 4.0), advanced)]
    pub shadow_cascade_count: u32,
    /// Screen-space contact shadow ray length in meters toward the sun (0 = off, 0.1..0.2 typical for characters)
    #[field(at_least = 0.0, step = 0.01, advanced)]
    pub contact_shadow_length_m: f32,
}

/// Color and rotation a timeline keys on the light this tick (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = RuntimeKey, runtime_of = DirectionalLight)]
pub struct DirectionalLightRuntime {
    pub color_keyed: bool,
    pub color: Vec3,
    pub rotation_keyed: bool,
    pub rotation: Quat,
}

/// Omnidirectional local light at the entity position
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct PointLight {
    /// RGB light color
    #[field(default = Vec3::splat(1.0), linear_color, at_least = 0.0)]
    pub color: Vec3,
    /// Luminous power in lumens, emitted in all directions (60 W bulb ~ 800, stage wash ~ 1000)
    #[field(default = 1000.0, at_least = 0.0, step = 10.0)]
    pub intensity_lm: f32,
    /// Distance in meters where the light fades to zero
    #[field(default = 8.0, at_least = 0.0, step = 0.1)]
    pub range_m: f32,
    /// Render six cube face shadow map tiles for this light
    pub cast_shadows: bool,
    /// Multiplier for volumetric scattering (0 = no beam)
    #[field(default = 1.0, at_least = 0.0, step = 0.05)]
    pub volumetric_scale: f32,
    /// Entity whose glowing mesh this light comes out of (bulb, sign): its glow follows the lumens and the color, and
    /// the light is counted once
    pub source_mesh: Option<EntityRef>,
}

/// Cone light shining along the entity's forward (local -Z)
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct SpotLight {
    /// RGB light color
    #[field(default = Vec3::splat(1.0), linear_color, at_least = 0.0)]
    pub color: Vec3,
    /// Lumens of an equivalent point light (cone angles do not change brightness, as in Unreal and Bevy); from a
    /// fixture's datasheet lumens: 2 * lumens / (1 - cos(outer half-angle))
    #[field(default = 1000.0, at_least = 0.0, step = 10.0)]
    pub intensity_lm: f32,
    /// Distance in meters where the light fades to zero
    #[field(default = 12.0, at_least = 0.0, step = 0.1)]
    pub range_m: f32,
    /// Half-angle in degrees with full intensity
    #[field(default = Degrees(18.0), range(0.0, 90.0), step = 0.5)]
    pub inner_cone_deg: Degrees,
    /// Half-angle in degrees where the cone fades to zero
    #[field(default = Degrees(26.0), range(0.0, 90.0), step = 0.5)]
    pub outer_cone_deg: Degrees,
    /// Render a shadow map tile for this light
    pub cast_shadows: bool,
    /// Multiplier for volumetric scattering (0 = no beam)
    #[field(default = 1.0, at_least = 0.0, step = 0.05)]
    pub volumetric_scale: f32,
    /// Toon characters use this light instead of the sun as their key light
    pub toon_key_light: bool,
    /// Cooked texture key of a light cookie projected along the cone (fitted around the outer cone, top toward the
    /// light's local +Y), tinting the light by its color, e.g. engine://lights/cookies/flashlight.png (empty = none)
    pub cookie_texture_path: Option<TexturePath>,
    /// Cooked key of an IES light profile scaling the light's brightness per direction (its brightest direction at
    /// full intensity), e.g. engine://lights/ies/downlight.ies (empty = none)
    pub ies_profile_path: Option<LightProfilePath>,
    /// Entity whose glowing mesh this light comes out of (bulb, sign): its glow follows the lumens and the color, and
    /// the light is counted once
    pub source_mesh: Option<EntityRef>,
}

/// Makes this entity's light flicker like a flame; only what is drawn changes, not the light's values
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct LightFlicker {
    /// How far the brightness swings to either side, as a share of it
    #[field(default = 0.3, range(0.0, 1.0), step = 0.05)]
    pub brightness_swing_ratio: f32,
    /// Slowest swings per second; faster, weaker ones ride on top
    #[field(default = 4.0, at_least = 0.0, step = 0.1)]
    pub speed_hz: f32,
    /// How far the light wanders from its place in meters, which makes shadows dance
    #[field(at_least = 0.0, step = 0.005)]
    pub sway_m: f32,
}

/// Glowing rectangle centered on the entity, facing local -Z
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct RectLight {
    /// RGB light color
    #[field(default = Vec3::splat(1.0), linear_color, at_least = 0.0)]
    pub color: Vec3,
    /// Luminous power in lumens of all lit sides together; the size never changes it
    #[field(default = 1000.0, at_least = 0.0, step = 10.0)]
    pub intensity_lm: f32,
    /// Width (local X) and height (local Y) in meters, times the entity's scale
    #[field(default = Vec2::splat(1.0), at_least = 0.0, step = 0.05)]
    pub size_m: Vec2,
    /// Also shine toward local +Z, with half of the lumens on each side
    pub two_sided: bool,
    /// Distance in meters where the light fades to zero
    #[field(default = 8.0, at_least = 0.0, step = 0.1)]
    pub range_m: f32,
    /// Render six cube face shadow map tiles from the center of the rectangle
    pub cast_shadows: bool,
    /// Multiplier for volumetric scattering (0 = none)
    #[field(default = 1.0, at_least = 0.0, step = 0.05)]
    pub volumetric_scale: f32,
    /// Entity whose glowing mesh this light comes out of (bulb, sign): its glow follows the lumens and the color, and
    /// the light is counted once
    pub source_mesh: Option<EntityRef>,
}

/// Texture projected along the entity's forward (local -Z) onto the surfaces inside a box
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct Decal {
    /// Cooked texture key whose color replaces the surface's base color where its alpha covers, image top toward
    /// local +Y, e.g. engine://decals/painted_arrow.png
    pub base_color_texture_path: Option<TexturePath>,
    /// RGB tint multiplying the texture
    #[field(default = Vec3::splat(1.0), linear_color, at_least = 0.0)]
    pub color: Vec3,
    /// How much of the texture's coverage replaces the surface (0 = invisible)
    #[field(default = 1.0, range(0.0, 1.0), step = 0.05)]
    pub opacity: f32,
    /// Roughness the covered surface moves toward by roughness_blend
    #[field(default = 0.5, range(0.0, 1.0), step = 0.05)]
    pub roughness: f32,
    /// How far the covered surface's roughness moves toward Roughness (0 = keeps its own)
    #[field(range(0.0, 1.0), step = 0.05)]
    pub roughness_blend: f32,
    /// How wet the texture's coverage makes the surface: damp ground darkens first, then turns glossy, and 1 is
    /// standing water. Set Opacity to 0 for clear water
    #[field(range(0.0, 1.0), step = 0.05)]
    pub wetness_ratio: f32,
    /// Box size in meters: width (local X), height (local Y) and projection depth (local Z), centered on the entity
    #[field(default = Vec3::new(1.0, 1.0, 0.5), at_least = 0.0, step = 0.05)]
    pub size_m: Vec3,
    /// Angle in degrees between a surface's normal and the way back toward the decal where the decal starts to fade
    #[field(default = Degrees(60.0), range(0.0, 90.0), step = 1.0)]
    pub fade_start_angle_deg: Degrees,
    /// Angle in degrees past which surfaces get none of the decal
    #[field(default = Degrees(80.0), range(0.0, 90.0), step = 1.0)]
    pub fade_end_angle_deg: Degrees,
    /// Decals with a higher order lie on top of overlapping ones
    pub sort_order: i32,
}

/// Plays a .sequence.json (cutscene, staged performance) on the scene entities its tracks are linked to; camera keys
/// and clips are placed from this entity's position and rotation
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct SequencePlayer {
    /// The .sequence.json file, e.g. game://sequences/intro.sequence.json
    pub sequence: Option<SequencePath>,
    /// Track name -> the entity that track moves, e.g. Camera -> CutsceneCamera
    pub bindings: BTreeMap<StringId, EntityRef>,
    /// Starts playing by itself; otherwise a SequencePlayRequest starts it
    pub play_on_start: bool,
}

/// Plays a sound cue at an animated entity on each Footstep notify of its animation
#[derive(Clone, Debug, Reflect, Component)]
pub struct FootstepSound {
    pub cue: Option<SoundCuePath>,
}

/// A room's reverb, heard while the active camera is inside its box
#[derive(Clone, Debug, Reflect, Component)]
pub struct ReverbZone {
    #[field(default = Vec3::splat(2.0))]
    pub half_extents_m: Vec3,
    #[field(default = 1.2, at_least = 0.05)]
    pub decay_sec: f32,
    #[field(default = -12.0)]
    pub wet_db: f32,
}

/// A sound of a place, played at the entity: looping, or once every random interval
#[derive(Clone, Debug, Reflect, Component)]
pub struct AmbientSound {
    pub cue: Option<SoundCuePath>,
    #[field(default = true)]
    pub looping: bool,
    #[field(default = 5.0, at_least = 0.0)]
    pub min_interval_sec: f32,
    #[field(default = 15.0, at_least = 0.0)]
    pub max_interval_sec: f32,
}

/// When an ambient sound plays next (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = RuntimeKey, runtime_of = AmbientSound)]
pub struct AmbientSoundRuntime {
    pub wait_sec: Option<f32>,
}

/// Particle effect file played along the entity's forward (local -Z): continuous emission while visible and bursts
/// requested by game code. Particles are visual only and are not entities
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct ParticleEffect {
    /// Content path of the .particle.json effect file
    pub effect_path: Option<ParticleEffectPath>,
    /// Continuous: emits while visible. Once: plays the effect once (a burst, then each emitter's duration) and
    /// removes this component. OnceThenDespawn: the same, then despawns the entity, for one made only for the effect.
    /// Repeat: plays it once, then again after its last particle has died
    #[field(default = ParticlePlayback::Continuous)]
    pub playback: ParticlePlayback,
}

/// Fixed-tick time a particle effect with an end has played (written by render_extract.particles_step)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = RenderExtractKey, runtime_of = ParticleEffect)]
pub struct ParticleEffectRuntime {
    /// Seconds the effect has played
    pub played_sec: f32,
}

/// Play state, time, length and load state runtime.sequences computed (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = RuntimeKey, runtime_of = SequencePlayer)]
pub struct SequencePlayerRuntime {
    /// What the values below are about
    pub sequence: Option<SequencePath>,
    pub playing: bool,
    pub started: bool,
    pub at_end: bool,
    pub time_sec: f32,
    pub duration_sec: f32,
    /// time_sec before it is rounded: what each tick adds to
    pub exact_time_sec: f64,
    pub cut_count: u32,
    pub seek_count: u32,
    pub clips_ready: bool,
    pub clips_loading: bool,
    pub audio_ready: bool,
}

/// Axis-aligned box that lights its inside with cubemaps captured at the entity position
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct ReflectionProbe {
    /// Half size of the influence box in meters (world axes; rotation and scale are ignored)
    #[field(default = Vec3::new(5.0, 3.0, 5.0), at_least = 0.0, step = 0.1)]
    pub half_extents_m: Vec3,
    /// Distance inside the box faces over which the probe fades into the sky light or a larger probe
    #[field(default = 1.0, at_least = 0.0, step = 0.05)]
    pub blend_distance_m: f32,
    /// A change forces a recapture
    #[field(transient)]
    pub recapture_serial: u32,
}

/// Axis-aligned box of realtime GI probes that light its inside with bounced light (needs GPU ray tracing)
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct GiVolume {
    /// Half size of the probe box in meters (world axes; rotation and scale are ignored)
    #[field(default = Vec3::new(5.0, 2.0, 5.0), at_least = 0.0, step = 0.1)]
    pub half_extents_m: Vec3,
    /// Distance between neighboring probes in meters (smaller = finer light, more probes to update)
    #[field(default = 1.0, at_least = 0.1, step = 0.05)]
    pub probe_spacing_m: f32,
}

/// Made while the game ran (a prefab a system spawned, a joining player's Player), not by the scene: scene saves
/// leave it out (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(runtime_only, fixed_at_spawn)]
pub struct RuntimeSpawned {}

/// In a multiplayer game every machine has this entity and sees its replicated fields. The engine adds it to
/// characters, moving bodies and everything with a replicated field; add it by hand only to an entity that nothing but
/// a game system moves
#[derive(Clone, Debug, Reflect, Component)]
pub struct Replicated {
    /// Number of the machine that steers it, 0 for the host
    #[field(read_only)]
    pub owner_peer: u32,
    /// A rule on this machine despawned it; it goes when the host despawns it
    #[field(read_only)]
    pub despawned_here: bool,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum SequenceAction {
    #[default]
    PlayFromStart,
    /// From TimeSec
    PlayFrom,
    /// Shows the moment at TimeSec and stands there
    HoldAt,
    Pause,
    /// Goes on after a Pause or a HoldAt; a sequence that is over stays so
    Resume,
}

/// Plays, holds, pauses or resumes a sequence player
#[derive(Clone, Debug, Reflect)]
pub struct SequencePlayRequest {
    /// Entity with a SequencePlayer
    pub target: EntityRef,
    pub action: SequenceAction,
    /// Sequence time for PlayFrom and HoldAt
    #[field(at_least = 0.0)]
    pub time_sec: f32,
}

impl SequencePlayRequest {
    pub fn play_from_start(target: EntityRef) -> Self {
        Self {
            target,
            ..Self::default()
        }
    }

    /// The time the sequence jumps to. None: it stays where it is.
    pub fn seek_sec(&self) -> Option<f32> {
        match self.action {
            SequenceAction::PlayFromStart => Some(0.0),
            SequenceAction::PlayFrom | SequenceAction::HoldAt => Some(self.time_sec),
            SequenceAction::Pause | SequenceAction::Resume => None,
        }
    }

    pub fn plays(&self) -> bool {
        !matches!(self.action, SequenceAction::HoldAt | SequenceAction::Pause)
    }
}
impl Request for SequencePlayRequest {}

/// Plays a sound once at an entity, or in 2D
#[derive(Clone, Debug, Reflect)]
pub struct SoundPlayRequest {
    /// Sound cue
    pub cue: SoundCuePath,
    /// Entity it plays at and follows; without one it plays in 2D
    pub emitter: Option<EntityRef>,
    /// Added to the cue's volume_db, such as louder for a harder hit; 0 plays the cue as it is
    pub volume_db: f32,
}
impl Request for SoundPlayRequest {}

/// One burst of every emitter of the ParticleEffect on an entity
#[derive(Clone, Debug, Reflect)]
pub struct ParticleBurstRequest {
    /// Entity with a ParticleEffect
    pub effect: EntityRef,
}
impl Request for ParticleBurstRequest {}

/// A playing sequence reached its end
#[derive(Clone, Debug, Reflect)]
pub struct SequenceFinishedMessage {
    /// Entity with the SequencePlayer
    pub player: EntityRef,
    /// The .sequence.json it played
    pub sequence: SequencePath,
}
impl Message for SequenceFinishedMessage {}

macro_rules! pose {
    ($type:ty) => {
        impl $type {
            pub fn forward(&self) -> Vec3 {
                math::safe_normalize(self.rotation * Vec3::NEG_Z, Vec3::NEG_Z)
            }
            pub fn up(&self) -> Vec3 {
                math::safe_normalize(self.rotation * Vec3::Y, Vec3::Y)
            }
            pub fn right(&self) -> Vec3 {
                math::safe_normalize(self.rotation * Vec3::X, Vec3::X)
            }
            pub fn transform_vector(&self, local: Vec3) -> Vec3 {
                self.rotation * (local * self.scale)
            }
            pub fn transform_point3(&self, local: Vec3) -> WorldPosition {
                self.position.translated(self.transform_vector(local))
            }
            pub fn inverse_transform_point3(&self, world: WorldPosition) -> Vec3 {
                self.rotation.inverse() * world.offset_from(self.position).as_vec3() / self.scale
            }
        }
    };
}
pose!(Transform);
pose!(GlobalTransform);

impl Transform {
    pub fn at(x: f64, y: f64, z: f64) -> Self {
        Self {
            position: WorldPosition::new(x, y, z),
            ..Self::default()
        }
    }

    pub fn look_at(&mut self, target: WorldPosition, world_up: Vec3) {
        let delta: DVec3 = target.offset_from(self.position);
        if delta.dot(delta) <= 1e-16 {
            return;
        }
        let forward = (delta * (1.0 / delta.dot(delta).sqrt())).as_vec3();
        let mut up = math::safe_normalize(world_up, Vec3::Y);
        if forward.dot(up).abs() > 0.9995 {
            up = if forward.z.abs() < 0.99 {
                Vec3::NEG_Z
            } else {
                Vec3::X
            };
        }
        let right = forward.cross(up).normalize();
        self.rotation = Quat::from_mat3(&Mat3::from_cols(right, right.cross(forward), -forward));
    }

    /// The serial only has to differ from the last one, so it may start over.
    pub fn mark_teleported(&mut self) {
        self.teleport_serial = self.teleport_serial.wrapping_add(1);
    }
}

impl GlobalTransform {
    pub(crate) fn of_root(local: &Transform) -> Self {
        Self {
            position: local.position,
            rotation: local.rotation,
            scale: local.scale,
            teleport_serial: local.teleport_serial,
        }
    }
}

impl Environment {
    pub fn wind_direction(&self) -> Vec3 {
        Quat::from_axis_angle(Vec3::Y, Radians::from(self.wind_yaw_deg).0) * Vec3::NEG_Z
    }
}

impl Camera {
    pub fn mark_cut(&mut self) {
        self.cut_serial = self.cut_serial.wrapping_add(1);
    }
}
impl SequencePlayerRuntime {
    pub fn is_running(&self) -> bool {
        self.started && !self.at_end
    }
}

impl GlobalTransform {
    /// The place that a child of `parent` needs to be here. `None` under a parent without a size.
    pub fn relative_to(
        &self,
        parent: &Self,
        socket: Option<&BoneSocketRuntime>,
    ) -> Option<Transform> {
        let to_parent = parent.rotation.inverse();
        let offset = to_parent.as_dquat() * self.position.offset_from(parent.position);
        let mut offset = offset / parent.scale.as_dvec3();
        let mut rotation = to_parent * self.rotation;
        let mut scale = self.scale / parent.scale;
        if let Some(socket) = socket.filter(|socket| socket.found) {
            let to_socket = socket.rotation.inverse();
            offset = to_socket.as_dquat() * (offset - socket.offset_m.as_dvec3())
                / socket.scale.as_dvec3();
            rotation = to_socket * rotation;
            scale /= socket.scale;
        }
        let place = Transform {
            position: WorldPosition::default() + offset,
            rotation: rotation.normalize(),
            scale,
            ..Transform::default()
        };
        (offset.is_finite() && scale.is_finite()).then_some(place)
    }

    pub(crate) fn of_child(&self, local: &Transform, socket: Option<&BoneSocketRuntime>) -> Self {
        let mut offset = local
            .position
            .offset_from(WorldPosition::default())
            .as_vec3();
        let mut rotation = local.rotation;
        let mut scale = local.scale;
        if let Some(socket) = socket.filter(|socket| socket.found) {
            offset = socket.offset_m + socket.rotation * (socket.scale * offset);
            rotation = (socket.rotation * rotation).normalize();
            scale = socket.scale * scale;
        }
        Self {
            position: self.transform_point3(offset),
            rotation: (self.rotation * rotation).normalize(),
            scale: self.scale * scale,
            // Only a change of the sum counts, so it may start over.
            teleport_serial: self.teleport_serial.wrapping_add(local.teleport_serial),
        }
    }
}
