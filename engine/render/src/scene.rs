//! What one picture shows.

use std::collections::{BTreeMap, BTreeSet};
use std::ops::Range;
use std::sync::Arc;

use plana_asset::builtin_primitives::BUILTIN_MESH_PATHS;
use plana_asset::material::Material;
use plana_asset::sea_shore::SeaShoreMap;
use plana_asset::water_flow::RiverBanks;
use plana_core::asset_path::{LightProfilePath, MaterialPath, MeshPath, TexturePath};
use plana_core::math::{Mat4, Quat, Vec2, Vec3, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_core::ui_draw::UiDrawList;

use crate::camera::Camera;
use crate::settings::{
    DecalSettings, EnvironmentSettings, LocalLightSettings, PostProcessSettings, ToonSettings,
    VolumetricSettings, Wind,
};
use crate::soft_ground::{Coating, GroundMarks, PlantPush, SnowGround};
use crate::uploads::Urgency;

/// A mesh that the engine makes itself, in the order of `BUILTIN_MESH_PATHS`.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum BuiltinMesh {
    Box,
    Sphere,
    Plane,
    Capsule,
    Cylinder,
    Cone,
    Ramp,
}

impl BuiltinMesh {
    pub const ALL: [Self; BUILTIN_MESH_PATHS.len()] = [
        Self::Box,
        Self::Sphere,
        Self::Plane,
        Self::Capsule,
        Self::Cylinder,
        Self::Cone,
        Self::Ramp,
    ];

    pub fn from_path(path: &str) -> Option<Self> {
        let place = BUILTIN_MESH_PATHS.iter().position(|&known| known == path)?;
        Some(Self::ALL[place])
    }
    pub fn path(self) -> &'static str {
        BUILTIN_MESH_PATHS[self as usize]
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ShadingOverride {
    #[default]
    FromMaterial,
    LitPbr,
    Unlit,
    Toon,
}

/// Where a mesh or an emitter stands.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Placement {
    pub position: WorldPosition,
    pub rotation: Quat,
    pub scale: Vec3,
}

impl Default for Placement {
    fn default() -> Self {
        Self {
            position: WorldPosition::default(),
            rotation: Quat::IDENTITY,
            scale: Vec3::splat(1.0),
        }
    }
}

impl Placement {
    pub fn camera_relative(&self, camera_origin: WorldPosition) -> Mat4 {
        let position = self.position.offset_from(camera_origin).as_vec3();
        Mat4::from_scale_rotation_translation(self.scale, self.rotation, position)
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct MorphWeight {
    /// Wins over the index, which is for meshes without target names. Empty when only the index is known.
    pub target_name: String,
    pub target_index: Option<u32>,
    pub weight: f32,
    pub previous_weight: f32,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct EyeLook {
    pub pupil_scale: f32,
    pub catchlight: f32,
    pub tremble: f32,
}

impl Default for EyeLook {
    fn default() -> Self {
        Self {
            pupil_scale: 1.0,
            catchlight: 1.0,
            tremble: 0.0,
        }
    }
}

/// Where the face of a character is and looks.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct FaceFrame {
    pub center: WorldPosition,
    pub forward: Vec3,
    pub right: Vec3,
    pub radius_m: f32,
    pub eye_look: EyeLook,
}

/// One of the many places where an object's mesh stands, in the space of the object.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct MeshCopy {
    pub position: Vec3,
    pub scale: f32,
    pub rotation: Quat,
    /// The copy shrinks away toward this distance from the camera.
    pub visible_distance_m: f32,
}

/// Copies that are drawn, and left out, together. The ones that are seen from furthest away come first.
#[derive(Clone, Debug, PartialEq)]
pub struct MeshCopyGroup {
    pub copies: Range<u32>,
    pub center: Vec3,
    /// Around the places, without the mesh.
    pub radius_m: f32,
    pub max_scale: f32,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct MeshCopies {
    pub copies: Vec<MeshCopy>,
    pub groups: Vec<MeshCopyGroup>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ObjectShape {
    /// `checker`: with the checker pattern that the engine makes itself in place of a material.
    Builtin { mesh: BuiltinMesh, checker: bool },
    /// The path of a cooked mesh.
    Cooked(StringId),
    /// The water of `RenderScene::sea`, drawn on a grid around the camera.
    Sea,
    /// The snow on `RenderScene::snow_ground`, drawn on grids around the camera.
    Snow,
}

/// The place of a pose's matrices in the lists of `RenderScene::poses`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct SkinnedBones {
    pub offset: u32,
    pub count: u32,
    /// In the lists of `RenderScene::previous_poses`; none when the last frame did not draw this pose.
    pub previous_offset: Option<u32>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct SceneObject {
    pub entity_id: u64,
    pub shape: ObjectShape,
    /// In place of the mesh's own materials.
    pub material: Option<StringId>,
    pub placement: Placement,
    /// In the last frame.
    pub previous_placement: Option<Placement>,
    /// Of the mesh in the model that it is a part of.
    pub mesh_to_model: Option<Mat4>,
    pub tint_color: Vec4,
    pub shader_params: Vec4,
    pub uv_scale: Vec2,
    /// What the materials' nits are multiplied by.
    pub emission_scale: Vec3,
    /// Index in `RenderScene::local_lights` of the light that shines from this mesh.
    pub source_of_light: Option<u32>,
    pub cast_shadows: bool,
    pub bones: Option<SkinnedBones>,
    /// In `RenderScene::morph_channels`.
    pub morph_channels: Range<u32>,
    /// In place of the radius that the mesh has at rest.
    pub bounds_radius_m: Option<f32>,
    pub lod_distance_scale: f32,
    pub forced_lod: Option<u32>,
    pub shading: ShadingOverride,
    /// Index in `RenderScene::mesh_copies` of the places the mesh is drawn at instead of once.
    pub copies: Option<u32>,
    /// Objects with the same value are parts of one character; none means the object stands alone.
    pub character_id: Option<u64>,
    pub face: Option<FaceFrame>,
    pub coating: Coating,
    /// Whatever its materials say.
    pub stands_in_wind: bool,
}

impl SceneObject {
    pub fn new(entity_id: u64, shape: ObjectShape, placement: Placement) -> Self {
        Self {
            entity_id,
            shape,
            material: None,
            placement,
            previous_placement: None,
            mesh_to_model: None,
            tint_color: Vec4::splat(1.0),
            shader_params: Vec4::ZERO,
            uv_scale: Vec2::splat(1.0),
            emission_scale: Vec3::splat(1.0),
            source_of_light: None,
            cast_shadows: true,
            bones: None,
            morph_channels: 0..0,
            bounds_radius_m: None,
            lod_distance_scale: 1.0,
            forced_lod: None,
            shading: ShadingOverride::FromMaterial,
            copies: None,
            character_id: None,
            face: None,
            coating: Coating::default(),
            stands_in_wind: false,
        }
    }

    pub fn camera_relative_model(&self, camera_origin: WorldPosition) -> Mat4 {
        self.model_at(&self.placement, camera_origin)
    }
    /// The matrix of the last frame; the present one for an object that is new.
    pub fn previous_camera_relative_model(&self, previous_camera_origin: WorldPosition) -> Mat4 {
        let placement = self.previous_placement.as_ref().unwrap_or(&self.placement);
        self.model_at(placement, previous_camera_origin)
    }

    fn model_at(&self, placement: &Placement, camera_origin: WorldPosition) -> Mat4 {
        let model = placement.camera_relative(camera_origin);
        self.mesh_to_model.map_or(model, |mesh| model * mesh)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct BonePaletteSlice {
    pub pose_key: u64,
    pub offset: u32,
    pub count: u32,
}

#[derive(Clone, Debug, Default)]
pub struct BonePaletteList {
    /// Sorted by pose key.
    pub slices: Vec<BonePaletteSlice>,
    pub matrices: Vec<Mat4>,
}

impl BonePaletteList {
    pub fn find(&self, pose_key: u64) -> Option<&BonePaletteSlice> {
        let found = self
            .slices
            .binary_search_by_key(&pose_key, |slice| slice.pose_key);
        found.ok().map(|index| &self.slices[index])
    }
}

/// The poses of a frame between two ticks. Both lists have the same slices, and are the same list when nothing
/// moved. The GPU blends them, so frames between the same ticks share the lists.
#[derive(Clone, Debug)]
pub struct Poses {
    pub from: Arc<BonePaletteList>,
    pub to: Arc<BonePaletteList>,
    pub alpha: f32,
}

impl Poses {
    pub fn matrix_count(&self) -> u32 {
        self.from.matrices.len() as u32
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct DebugLine {
    /// Relative to the camera.
    pub start: Vec3,
    pub end: Vec3,
    pub color: Vec4,
    pub depth_test: bool,
}

#[derive(Clone, Debug, PartialEq)]
pub enum LocalLightShape {
    Point,
    Spot(SpotLight),
    Rect { half_size_m: Vec2, two_sided: bool },
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct SpotLight {
    pub inner_cone_radians: f32,
    pub outer_cone_radians: f32,
    /// Whether it lights toon characters as the sun does.
    pub toon_key_light: bool,
    pub cookie_texture: Option<TexturePath>,
    pub light_profile: Option<LightProfilePath>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct LocalLight {
    pub shape: LocalLightShape,
    pub position: WorldPosition,
    pub direction: Vec3,
    pub right: Vec3,
    pub color: Vec3,
    /// Candelas, or nits for a rectangle, times the camera exposure.
    pub intensity: f32,
    pub range_m: f32,
    pub cast_shadows: bool,
    pub volumetric_scale: f32,
    /// Glowing area of the mesh the light shines from; 0 without such a mesh.
    pub source_area_m2: f32,
    pub entity_id: u64,
    /// The `ParticleEmitter::effect_key` of the effect that it belongs to.
    pub effect_key: Option<u64>,
}

impl LocalLight {
    pub fn new(shape: LocalLightShape, position: WorldPosition) -> Self {
        Self {
            shape,
            position,
            direction: Vec3::NEG_Z,
            right: Vec3::X,
            color: Vec3::splat(1.0),
            intensity: 1.0,
            range_m: 8.0,
            cast_shadows: false,
            volumetric_scale: 1.0,
            source_area_m2: 0.0,
            entity_id: 0,
            effect_key: None,
        }
    }
}

/// A lamp that is far away, seen itself.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LightGlow {
    pub position: WorldPosition,
    /// The candelas of each color to every side, times the camera exposure.
    pub intensity: Vec3,
    pub size_m: f32,
}

#[derive(Clone, Debug)]
pub struct Decal {
    pub position: WorldPosition,
    pub right: Vec3,
    pub up: Vec3,
    pub forward: Vec3,
    pub half_extents_m: Vec3,
    pub base_color_texture: Option<TexturePath>,
    pub color: Vec3,
    pub opacity: f32,
    pub roughness: f32,
    pub roughness_blend: f32,
    pub wetness_ratio: f32,
    pub cos_fade_start: f32,
    pub cos_fade_end: f32,
    pub sort_order: i32,
    /// With banks the decal is their box, looking down with `up` along -Z of the map, and wets everything up to their
    /// height, whichever way it faces.
    pub banks: Option<Arc<RiverBanks>>,
}

impl Default for Decal {
    fn default() -> Self {
        Self {
            position: WorldPosition::default(),
            right: Vec3::X,
            up: Vec3::Y,
            forward: Vec3::NEG_Z,
            half_extents_m: Vec3::new(0.5, 0.5, 0.25),
            base_color_texture: None,
            color: Vec3::splat(1.0),
            opacity: 1.0,
            roughness: 0.5,
            roughness_blend: 0.0,
            wetness_ratio: 0.0,
            cos_fade_start: 0.5,
            cos_fade_end: 0.17,
            sort_order: 0,
            banks: None,
        }
    }
}

/// The most keys of a curve over a particle's life.
pub const PARTICLE_CURVE_MAX_KEYS: usize = 8;

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ParticleCurveKey<T> {
    pub life_fraction: f32,
    pub value: T,
}

#[derive(Clone, Debug, PartialEq)]
pub enum ParticleShape {
    Sprite,
    Ribbon,
    Mesh(MeshPath),
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ParticleCollision {
    pub bounce: f32,
    pub friction: f32,
    pub lifetime_loss: f32,
    pub surface_thickness_m: f32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct ParticleFlipbook {
    pub columns: u32,
    pub rows: u32,
    pub motion_texture: Option<TexturePath>,
    pub frames_per_sec: f32,
    pub random_start_frame: bool,
    pub skip_frames: u32,
}

#[derive(Clone, Debug, PartialEq)]
pub struct ParticleDissolve {
    pub texture: TexturePath,
    /// How much is gone.
    pub amount: Vec<ParticleCurveKey<f32>>,
    pub edge_width: f32,
    pub aligned: bool,
    pub edge_radiance: Vec3,
}

/// Pairs are the least and the most of what each particle gets.
#[derive(Clone, Debug, PartialEq)]
pub struct ParticleEmitter {
    pub key: u64,
    /// The same for all emitters of one effect, which stand next to each other in the scene: their smoke shades each
    /// other.
    pub effect_key: u64,
    pub max_particles: u32,
    pub origin: WorldPosition,
    pub axis: Vec3,
    pub moves_with_effect: bool,
    pub spawns_continuously: bool,
    pub cone_half_angle_radians: f32,
    pub cone_inner_half_angle_radians: f32,
    pub spawn_sphere_radius_m: f32,
    pub spawn_ring_radius_m: f32,
    pub spawn_ring_width_m: f32,
    pub speed_mps: Vec2,
    pub lifetime_sec: Vec2,
    pub size_m: Vec2,
    pub color_min: Vec4,
    pub color_max: Vec4,
    pub acceleration_mps2: Vec3,
    pub drag_per_sec: f32,
    pub turbulence_strength_mps2: f32,
    pub turbulence_scale_m: f32,
    pub vortex_pull_mps2: f32,
    pub vortex_swirl_mps2: f32,
    pub vortex_end_radius_m: f32,
    pub size_over_life: Vec<ParticleCurveKey<f32>>,
    pub color_over_life: Vec<ParticleCurveKey<Vec4>>,
    /// With what the last picture shows.
    pub collision: Option<ParticleCollision>,
    pub rotation_radians: Vec2,
    pub rotation_speed_radians_per_sec: Vec2,
    pub emissive_scale: f32,
    pub lit: bool,
    pub additive: bool,
    pub refraction_strength: f32,
    pub texture: Option<TexturePath>,
    pub six_way_negative_texture: Option<TexturePath>,
    pub self_shadow: f32,
    pub shades_effect: bool,
    pub flipbook: ParticleFlipbook,
    pub standing_height_ratio: f32,
    pub faces_effect: bool,
    pub velocity_stretch_sec: f32,
    pub uv_scroll_per_sec: Vec2,
    pub alpha_mask: Option<TexturePath>,
    pub emission_texture: Option<TexturePath>,
    pub distortion_texture: Option<TexturePath>,
    pub distortion_strength: f32,
    pub distortion_scroll_per_sec: Vec2,
    pub dissolve: Option<ParticleDissolve>,
    pub shape: ParticleShape,
    pub sort_priority: i32,
    pub material: Option<MaterialPath>,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ParticleSpawn {
    pub emitter_key: u64,
    pub count: u32,
    pub seed: u32,
    pub origin: WorldPosition,
    /// The particles of an emitter that spawns continuously start all along the way from here.
    pub previous_origin: WorldPosition,
    pub axis: Vec3,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct ParticleStep {
    pub delta_sec: f32,
    pub spawns: Vec<ParticleSpawn>,
}

/// A body in the surface of water, taken as an ellipsoid.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct WaterContact {
    pub center: WorldPosition,
    /// Through the water, since the step before.
    pub moved_m: Vec3,
    pub water_velocity_mps: Vec3,
    pub surface_y: f64,
    pub half_width_m: f32,
    pub half_height_m: f32,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct WaterStep {
    pub tick: u64,
    pub delta_sec: f32,
    pub contacts: Vec<WaterContact>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct SeaPoint {
    /// Of the water that rests at this place.
    pub offset_m: Vec3,
    pub velocity_mps: Vec3,
    pub slope: Vec2,
    pub foam: f32,
}

/// A square of waves that repeats over the whole sea, along the x and z of the object that is the sea.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct SeaPatch {
    pub size_m: f32,
    /// `CELLS` x `CELLS`.
    pub points: Vec<SeaPoint>,
}

impl SeaPatch {
    pub const CELLS: usize = 128;
}

/// The beach the waves of the sea run up.
#[derive(Clone, Debug)]
pub struct SeaShore {
    pub map: Arc<SeaShoreMap>,
    /// Of the terrain it was baked over.
    pub position: WorldPosition,
    pub rotation: Quat,
    pub wave_height_m: f32,
    pub wave_period_sec: f32,
}

#[derive(Clone, Debug)]
pub struct Sea {
    pub time_sec: f64,
    pub half_extents_xz_m: Vec2,
    pub patches: [SeaPatch; 3],
    pub shore: Option<SeaShore>,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ReflectionProbe {
    pub entity_id: u64,
    pub position: WorldPosition,
    pub half_extents_m: Vec3,
    pub blend_distance_m: f32,
    /// Another value captures the probe again.
    pub recapture_serial: u32,
}

/// Light probes around the camera, which move with it.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct GiGrid {
    pub probe_counts: [u32; 3],
    pub spacing_m: f32,
}

impl GiGrid {
    /// Those that light a game, the finest first: from the room around the camera to 160 m away.
    pub const OF_GAMES: [Self; 5] = {
        const fn grid(spacing_m: f32) -> GiGrid {
            GiGrid {
                probe_counts: [20, 8, 20],
                spacing_m,
            }
        }
        [grid(1.0), grid(2.0), grid(4.0), grid(8.0), grid(16.0)]
    };
}

/// Materials that are drawn in place of the files with these paths.
pub type MaterialOverrides = BTreeMap<String, Material>;

/// What was taken out of a scene to measure how much faster it is drawn without.
#[derive(Clone, Debug, Default)]
pub struct LeftOut {
    /// Their particles stay for later frames.
    pub emitters: Vec<ParticleEmitter>,
    /// The paths of materials in whose place the plain one of the engine is drawn.
    pub materials: BTreeSet<String>,
}

#[derive(Clone, Debug)]
pub struct RenderScene {
    /// Else what is not on the GPU yet is drawn in a later frame.
    pub wait_for_assets: bool,
    pub sim_tick: u64,
    pub delta_sec: f32,
    pub elapsed_sec: f32,
    pub camera: Camera,
    /// Another value for a camera that jumped: nothing of the last picture is used then.
    pub camera_cut_key: u64,
    pub direction_to_sun: Vec3,
    pub environment: EnvironmentSettings,
    pub wind: Wind,
    /// How far the clouds have drifted. Not in `EnvironmentSettings`: that is no new light to wait for.
    pub cloud_travel_m: Vec3,
    /// On open ground where nobody walked; 0 without snow.
    pub snow_depth_m: f32,
    /// Lights, sky and particles arrive multiplied by this already; materials keep their nits.
    pub camera_exposure: f32,
    pub post_process: PostProcessSettings,
    pub toon: ToonSettings,
    pub objects: Vec<SceneObject>,
    /// Meshes that may have to be there from one frame to the next, such as the pieces of a wall that can break.
    pub coming_meshes: BTreeSet<StringId>,
    /// Meshes that the GPU need not keep. It keeps the others until the next scene.
    pub gone_meshes: Vec<StringId>,
    /// The GPU keeps the places as long as someone holds them.
    pub mesh_copies: Vec<Arc<MeshCopies>>,
    pub local_lights: Vec<LocalLight>,
    /// Those too far away for their shadows and beams to be seen. They light surfaces, but nothing that rays hit.
    pub far_lights: Vec<LocalLight>,
    pub light_glows: Vec<LightGlow>,
    pub local_light_settings: LocalLightSettings,
    pub volumetrics: VolumetricSettings,
    pub decals: Vec<Decal>,
    pub decal_settings: DecalSettings,
    pub reflection_probes: Vec<ReflectionProbe>,
    /// The finest first; light bounces only within them.
    pub gi_grids: Vec<GiGrid>,
    pub poses: Option<Poses>,
    pub previous_poses: Option<Poses>,
    pub morph_channels: Vec<MorphWeight>,
    pub debug_lines: Vec<DebugLine>,
    /// The tools outline these.
    pub selected_entity_ids: BTreeSet<u64>,
    /// Of the game, over everything else.
    pub ui: UiDrawList,
    pub particle_emitters: Vec<ParticleEmitter>,
    pub particle_steps: Vec<ParticleStep>,
    pub particle_frame: u64,
    /// Of the last ticks, oldest first, drawn before or not.
    pub water_steps: Vec<WaterStep>,
    pub sea: Option<Sea>,
    pub ground_marks: Arc<GroundMarks>,
    /// Of the last seconds.
    pub plant_pushes: Vec<PlantPush>,
    pub snow_ground: Option<SnowGround>,
    pub material_overrides: Arc<MaterialOverrides>,
    /// Only for `Renderer::measure`. The light that reflection probes captured stays as it is then.
    pub left_out: Option<LeftOut>,
}

impl RenderScene {
    pub(crate) fn urgency(&self) -> Urgency {
        if self.wait_for_assets {
            Urgency::Now
        } else {
            Urgency::WhenReady
        }
    }
}

impl Default for RenderScene {
    fn default() -> Self {
        Self {
            wait_for_assets: true,
            sim_tick: 0,
            delta_sec: 1.0 / 60.0,
            elapsed_sec: 0.0,
            camera: Camera::default(),
            camera_cut_key: 0,
            direction_to_sun: Vec3::new(0.55, 0.80, 0.65).normalize(),
            environment: EnvironmentSettings::default(),
            wind: Wind::default(),
            cloud_travel_m: Vec3::ZERO,
            snow_depth_m: 0.0,
            camera_exposure: 1.0,
            post_process: PostProcessSettings::default(),
            toon: ToonSettings::default(),
            objects: Vec::new(),
            coming_meshes: BTreeSet::new(),
            gone_meshes: Vec::new(),
            mesh_copies: Vec::new(),
            local_lights: Vec::new(),
            far_lights: Vec::new(),
            light_glows: Vec::new(),
            local_light_settings: LocalLightSettings::default(),
            volumetrics: VolumetricSettings::default(),
            decals: Vec::new(),
            decal_settings: DecalSettings::default(),
            reflection_probes: Vec::new(),
            gi_grids: Vec::new(),
            poses: None,
            previous_poses: None,
            morph_channels: Vec::new(),
            debug_lines: Vec::new(),
            selected_entity_ids: BTreeSet::new(),
            ui: UiDrawList::default(),
            particle_emitters: Vec::new(),
            particle_steps: Vec::new(),
            particle_frame: 0,
            water_steps: Vec::new(),
            sea: None,
            ground_marks: Arc::default(),
            plant_pushes: Vec::new(),
            snow_ground: None,
            material_overrides: Arc::default(),
            left_out: None,
        }
    }
}
