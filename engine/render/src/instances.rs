//! What the shaders need to know about each object of a scene, and which of them the GPU cannot draw by itself.

use std::ops::Range;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_asset::format::{PartRole, ShadingModel, toon_flag, vertex_flag};
use plana_core::math::{Mat3, Mat4, Quat, Vec3, Vec4, WorldPosition, safe_normalize};
use plana_core::reflect::NamedEnum;
use plana_rhi::{Gpu, RayTriangles};
use rustc_hash::FxHashMap;

use crate::assets::GpuAssets;
use crate::camera::{Camera, ViewShape};
use crate::deform_jobs::{DeformJobs, Pose};
use crate::draw_lists::SurfaceKind;
use crate::frustum::Frustum;
use crate::geometry::{LodRange, MeshPart, Winding};
use crate::globals::AVERAGED_MIP_BIAS;
use crate::gpu_types::{
    GpuInstanceData, GpuMaterialData, INSTANCE_FLAG_ALPHA_BLEND, INSTANCE_FLAG_ALPHA_MASK,
    INSTANCE_FLAG_CAST_SHADOW, INSTANCE_FLAG_CASTER_NEEDS_FRAGMENT, INSTANCE_FLAG_COLOR0,
    INSTANCE_FLAG_CUSTOM_SHADER, INSTANCE_FLAG_DEFORMED, INSTANCE_FLAG_DOUBLE_SIDED,
    INSTANCE_FLAG_HAIR_STENCIL, INSTANCE_FLAG_HAS_EXTRA, INSTANCE_FLAG_LIGHT_SOURCE,
    INSTANCE_FLAG_OUTLINE, INSTANCE_FLAG_OUTLINE_NORMAL, INSTANCE_FLAG_OVERRIDE_SHADING,
    INSTANCE_FLAG_PARTICLE, INSTANCE_FLAG_SNOW, INSTANCE_FLAG_STANDS_IN_WIND, INSTANCE_FLAG_TOON,
    INSTANCE_FLAG_UV1, INSTANCE_LOD_LEVEL_SHIFT, INSTANCE_OVERRIDE_MODEL_SHIFT,
    MATERIAL_FLAG_ALPHA_BLEND, MATERIAL_FLAG_ALPHA_MASK, MATERIAL_FLAG_DOUBLE_SIDED, columns,
};
use crate::materials::{BuiltinMaterial, MaterialTable};
use crate::passes::snow_mesh;
use crate::probe_grids::AxisBox;
use crate::scene::{
    EyeLook, FaceFrame, MeshCopies, MeshCopyGroup, ObjectShape, ReflectionProbe, RenderScene,
    SceneObject, ShadingOverride,
};
use crate::settings::{AntiAliasingMode, ToonShadingParams};
use crate::transparent_order::{Transparent, TransparentItem};
use crate::uploads::Urgency;

/// Rounded down to what the caster maps can tell apart.
const MAX_CHARACTER_ID: u32 = 255;

fn largest_scale(model: &Mat4) -> f32 {
    let length = |c: usize| model.col(c).truncate().length();
    length(0).max(length(1)).max(length(2)).max(0.001)
}

/// How an object stands before the camera, the same for all parts of its mesh.
struct ObjectFrame {
    model: Mat4,
    previous_model: Mat4,
    /// From the mesh to the space that the copies of it stand in.
    copy_local_model: Mat4,
    largest_scale: f32,
    winding: Winding,
}

impl ObjectFrame {
    fn new(object: &SceneObject, camera: WorldPosition, previous_camera: WorldPosition) -> Self {
        let mut model = object.camera_relative_model(camera);
        let mut previous_model = object.previous_camera_relative_model(previous_camera);
        let is_mirrored = Mat3::from_mat4(model).determinant() < 0.0;
        let mut copy_local_model = Mat4::IDENTITY;
        if let (Some(_), Some(mesh_to_model)) = (object.copies, object.mesh_to_model) {
            let model_to_mesh = mesh_to_model.inverse();
            model *= model_to_mesh;
            previous_model *= model_to_mesh;
            copy_local_model = mesh_to_model;
        }
        Self {
            largest_scale: largest_scale(&model),
            winding: if is_mirrored {
                Winding::Reversed
            } else {
                Winding::AsCooked
            },
            model,
            previous_model,
            copy_local_model,
        }
    }

    fn root(&self) -> Vec3 {
        self.model.w_axis.truncate()
    }
}

/// What is drawn of an object at once: the object itself, or a group of its copies.
#[derive(Clone, Copy)]
struct DrawnCopies<'a> {
    group: Option<&'a MeshCopyGroup>,
    first: u32,
    count: u32,
}

const ITSELF: DrawnCopies<'static> = DrawnCopies {
    group: None,
    first: u32::MAX,
    count: 1,
};

struct Bounds {
    center: Vec3,
    radius_m: f32,
    /// Without the room that moving bones and copies need.
    rest_radius_m: f32,
}

impl Bounds {
    fn of_part(object: &SceneObject, part: &MeshPart, frame: &ObjectFrame) -> Self {
        let center = frame.model.transform_point3(part.center);
        let radius_m = part.radius_m * frame.largest_scale;
        let from_root = (center - frame.root()).length();
        let rest = Self {
            center,
            radius_m,
            rest_radius_m: radius_m,
        };
        if let Some(wanted) = object.bounds_radius_m {
            return Self {
                center: frame.root(),
                radius_m: wanted.max(from_root + radius_m),
                ..rest
            };
        }
        if object.bones.is_some() {
            return Self {
                radius_m: (radius_m * 1.25).max(from_root + 0.55 * frame.largest_scale),
                ..rest
            };
        }
        rest
    }

    fn of_copies(group: &MeshCopyGroup, part: &MeshPart, frame: &ObjectFrame) -> Self {
        let mesh_center = frame.copy_local_model.transform_point3(part.center);
        let mesh_radius_m =
            mesh_center.length() + part.radius_m * largest_scale(&frame.copy_local_model);
        let copy_radius_m = mesh_radius_m * group.max_scale * frame.largest_scale;
        Self {
            center: frame.model.transform_point3(group.center),
            radius_m: group.radius_m * frame.largest_scale + copy_radius_m,
            rest_radius_m: copy_radius_m,
        }
    }

    fn sphere(&self) -> Vec4 {
        self.center.extend(self.radius_m)
    }
}

/// How far the wind, and bodies that push plants, can carry the top of a mesh that is this high.
fn wind_reach_m(material: &GpuMaterialData, scene: &RenderScene, height_m: f32) -> f32 {
    const REFERENCE_WIND_MPS: f32 = 10.0;
    const SWAY_SHARE: f32 = 0.25;
    if material.wind_bend <= 0.0 && material.wind_flutter_m <= 0.0 {
        return 0.0;
    }
    let wind = &scene.wind;
    let push =
        wind.velocity_mps.length() / REFERENCE_WIND_MPS * (1.0 + wind.gustiness + SWAY_SHARE);
    let is_pushed = material.wind_bend > 0.0 && !scene.plant_pushes.is_empty();
    let bend_m = if is_pushed {
        height_m
    } else {
        (push * material.wind_bend * height_m * height_m).min(height_m)
    };
    bend_m + push * material.wind_flutter_m
}

/// From the camera to the nearest place of what lies in the bounds.
fn distance_to(bounds: &Bounds) -> f32 {
    (bounds.center.length() - bounds.radius_m.max(0.0)).max(0.0)
}

/// How much of the world a pixel covers at that distance.
fn pixel_size_m(shape: ViewShape, picture_height: u32, distance_m: f32) -> f32 {
    2.0 * shape.half_extent_at(distance_m).y / picture_height.max(1) as f32
}

/// The coarsest level that strays from the full mesh by no more than the allowed error.
fn select_lod(levels: &[LodRange], allowed_error_m: f32) -> usize {
    let coarser = levels.iter().skip(1);
    coarser
        .take_while(|level| level.simplify_error_m <= allowed_error_m)
        .count()
}

/// The copies that the camera is near enough to see, which come first in the group.
fn count_seen_copies(copies: &MeshCopies, group: &MeshCopyGroup, frame: &ObjectFrame) -> u32 {
    let center = frame.model.transform_point3(group.center);
    let nearest_m = (center.length() - group.radius_m * frame.largest_scale).max(0.0);
    let in_group = &copies.copies[group.copies.start as usize..group.copies.end as usize];
    in_group.partition_point(|copy| copy.visible_distance_m > nearest_m) as u32
}

/// How the material of a part, or the object over it, wants it shaded.
#[derive(Clone, Copy)]
struct PartShading {
    is_toon: bool,
    is_transparent: bool,
    role: PartRole,
    toon_flags: u32,
}

impl PartShading {
    fn new(object: &SceneObject, material: &GpuMaterialData) -> Self {
        let is_toon = match object.shading {
            ShadingOverride::FromMaterial => material.shading_model == ShadingModel::Toon as u32,
            other => other == ShadingOverride::Toon,
        };
        let role = PartRole::ALL
            .iter()
            .map(|&(_, role)| role)
            .find(|&role| role as u32 == material.part_role);
        Self {
            is_toon,
            is_transparent: material.material_flags & MATERIAL_FLAG_ALPHA_BLEND != 0,
            role: role.unwrap_or_default(),
            toon_flags: material.toon_flags,
        }
    }

    fn is_eye_or_brow(self) -> bool {
        matches!(self.role, PartRole::Eye | PartRole::Brow)
    }

    fn instance_flags(self, toon: &ToonShadingParams) -> u32 {
        if !self.is_toon {
            return 0;
        }
        let mut flags = INSTANCE_FLAG_TOON;
        if self.is_transparent {
            return flags;
        }
        let has_outline = self.toon_flags & toon_flag::DISABLE_OUTLINE == 0;
        if toon.outline.enabled && has_outline && !self.is_eye_or_brow() {
            flags |= INSTANCE_FLAG_OUTLINE;
        }
        if self.role == PartRole::Hair {
            flags |= INSTANCE_FLAG_HAIR_STENCIL;
        }
        flags
    }

    fn opacity_through_hair(self, toon: &ToonShadingParams) -> f32 {
        let through = &toon.eyes_through_hair;
        let is_hidden = self.toon_flags & toon_flag::DISABLE_SEE_THROUGH != 0;
        if !self.is_toon || !through.enabled || is_hidden {
            return 0.0;
        }
        match self.role {
            PartRole::Eye => through.eye_opacity,
            PartRole::Brow => through.brow_opacity,
            _ => 0.0,
        }
    }
}

fn object_flags(object: &SceneObject) -> u32 {
    let model = match object.shading {
        ShadingOverride::FromMaterial => None,
        ShadingOverride::LitPbr => Some(ShadingModel::LitPbr),
        ShadingOverride::Unlit => Some(ShadingModel::Unlit),
        ShadingOverride::Toon => Some(ShadingModel::Toon),
    };
    let model = model.map_or(0, |model| {
        INSTANCE_FLAG_OVERRIDE_SHADING | (model as u32) << INSTANCE_OVERRIDE_MODEL_SHIFT
    });
    model
        | translate_flags(
            u32::from(object.cast_shadows)
                | u32::from(object.source_of_light.is_some()) << 1
                | u32::from(object.stands_in_wind) << 2,
            &[
                (1, INSTANCE_FLAG_CAST_SHADOW),
                (1 << 1, INSTANCE_FLAG_LIGHT_SOURCE),
                (1 << 2, INSTANCE_FLAG_STANDS_IN_WIND),
            ],
        )
}

fn translate_flags(flags: u32, meanings: &[(u32, u32)]) -> u32 {
    let set = meanings.iter().filter(|(from, _)| flags & from != 0);
    set.fold(0, |all, (_, to)| all | to)
}

const VERTEX_FLAGS: [(u32, u32); 4] = [
    (vertex_flag::HAS_EXTRA_STREAM, INSTANCE_FLAG_HAS_EXTRA),
    (vertex_flag::HAS_COLOR0, INSTANCE_FLAG_COLOR0),
    (vertex_flag::HAS_TEXTURE_COORDINATE1, INSTANCE_FLAG_UV1),
    (
        vertex_flag::HAS_OUTLINE_NORMAL,
        INSTANCE_FLAG_OUTLINE_NORMAL,
    ),
];

const MATERIAL_FLAGS: [(u32, u32); 3] = [
    (MATERIAL_FLAG_DOUBLE_SIDED, INSTANCE_FLAG_DOUBLE_SIDED),
    (MATERIAL_FLAG_ALPHA_BLEND, INSTANCE_FLAG_ALPHA_BLEND),
    (
        MATERIAL_FLAG_ALPHA_MASK,
        INSTANCE_FLAG_ALPHA_MASK | INSTANCE_FLAG_CASTER_NEEDS_FRAGMENT,
    ),
];

/// The reverse of `UnpackEyeLook` in ToonEyes.slang: three bytes in the whole part of a number.
fn pack_eye_look(look: &EyeLook) -> f32 {
    let byte = |value: f32| (value.clamp(0.0, 1.0) * 255.0).round();
    byte(look.pupil_scale * (128.0 / 255.0))
        + byte(look.catchlight) * 256.0
        + byte(look.tremble) * 65536.0
}

/// The face center with its radius, the way it looks and the way to its right.
fn face_places(
    face: Option<&FaceFrame>,
    frame: &ObjectFrame,
    bounds: &Bounds,
    camera: WorldPosition,
) -> [Vec4; 3] {
    let turned = |direction: Vec3| Mat3::from_mat4(frame.model) * direction;
    let (center, radius_m, forward, right, look) = match face {
        Some(face) => (
            face.center.offset_from(camera).as_vec3(),
            face.radius_m.max(0.01),
            face.forward,
            face.right,
            face.eye_look,
        ),
        None => (
            frame.root(),
            bounds.rest_radius_m.max(0.05),
            turned(Vec3::NEG_Z),
            turned(Vec3::X),
            EyeLook::default(),
        ),
    };
    [
        center.extend(radius_m),
        safe_normalize(forward, Vec3::NEG_Z).extend(0.0),
        safe_normalize(right, Vec3::X).extend(pack_eye_look(&look)),
    ]
}

/// An instance that some pass draws by a call of its own. Only those that the camera sees are listed.
#[derive(Clone, Debug)]
pub struct SingleDraw {
    pub instance: u32,
    pub is_double_sided: bool,
    pub is_toon: bool,
    pub is_transparent: bool,
    /// Of a toon character: the face, the eyes and the brows.
    pub is_face_part: bool,
    /// A face part that can lie over the eyes.
    pub covers_eyes: bool,
    /// 0 for what does not show through hair.
    pub opacity_through_hair: f32,
    pub custom_shader: Option<Arc<str>>,
    pub distance_squared: f32,
}

/// What of the scene can show in the picture, for work that is left out when it cannot.
pub struct Sight {
    pub camera: Frustum,
    pub to_sun: Vec3,
    pub lights_with_shadows: Vec<Frustum>,
    /// Rays or mirrors reach everything.
    pub reaches_everything: bool,
}

impl Sight {
    fn needs(&self, sphere: Vec4, casts_shadow: bool) -> bool {
        self.reaches_everything
            || self.camera.sees(sphere)
            || casts_shadow
                && (self.camera.sees_sun_shadow(sphere, self.to_sun)
                    || self
                        .lights_with_shadows
                        .iter()
                        .any(|light| light.sees(sphere)))
    }
}

/// The particles of one emitter that are meshes.
pub struct ParticleMeshes {
    pub instances: Range<usize>,
    /// Of each particle, one instance for each.
    pub part_count: usize,
    /// The parts of each level of detail, from fine to coarse. The GPU picks a level for each particle.
    pub levels: Vec<Vec<LodRange>>,
}

/// All parts at each level that any of them has. A part without that many stays at its coarsest.
fn levels_of(parts: &[MeshPart]) -> Vec<Vec<LodRange>> {
    let most = parts.iter().map(|part| part.lod_count).max().unwrap_or(0);
    (0..most)
        .map(|level| {
            let at_level = |part: &MeshPart| part.lods[level.min(part.lod_count - 1)];
            parts.iter().map(at_level).collect()
        })
        .collect()
}

/// The memory of the lists of a frame, for the next one.
#[derive(Default)]
pub struct InstanceLists {
    data: Vec<GpuInstanceData>,
    vertex_counts: Vec<u32>,
    boxes: Vec<AxisBox>,
}

/// The instances of a frame.
#[derive(Default)]
pub struct Instances {
    pub data: Vec<GpuInstanceData>,
    pub particle_meshes: Vec<ParticleMeshes>,
    /// The parts of `RenderScene::coming_meshes` that are on the graphics card and look the same from any distance.
    pub coming: Vec<RayTriangles>,
    /// Rays miss copies, so their shadows come from the shadow maps.
    pub has_copies_with_shadows: bool,
    /// Of the drawn level of detail of each instance.
    pub vertex_counts: Vec<u32>,
    /// Around each instance but the particles.
    pub boxes: Vec<AxisBox>,
    /// Which kinds of surfaces the main view has, by `SurfaceKind::index`.
    pub has_kind: [bool; SurfaceKind::COUNT],
    pub singles: Vec<SingleDraw>,
    /// The places in `data` of what is selected in the tools.
    pub selected: Vec<u32>,
    pub deform: DeformJobs,
    pub outline_count: u32,
    pub hair_count: u32,
    pub toon_count: u32,
    pub triangle_count: u64,
}

/// What instances are made from.
pub struct InstanceSource<'a> {
    pub gpu: &'a Gpu,
    pub scene: &'a RenderScene,
    pub camera: Camera,
    pub previous_camera: WorldPosition,
    pub picture_height: u32,
    pub sight: Sight,
    /// The probe that this frame captures the light around.
    pub captured_probe: Option<&'a ReflectionProbe>,
    pub manager: &'a AssetManager,
}

struct Filler<'a> {
    source: &'a InstanceSource<'a>,
    assets: &'a mut GpuAssets,
    instances: Instances,
    /// All parts of one character have the same id, so that a toon surface can tell its own casters from the rest.
    character_ids: FxHashMap<u64, u32>,
    character_count: u32,
    shaders: FxHashMap<String, Arc<str>>,
}

/// What is the same for all parts of an object, some of it made when the first part needs it.
struct PreparedObject<'a> {
    object: &'a SceneObject,
    frame: ObjectFrame,
    morphs: Option<Range<u32>>,
    character_id: Option<u32>,
}

impl Instances {
    pub fn new(source: &InstanceSource<'_>, assets: &mut GpuAssets) -> Self {
        let mut lists = std::mem::take(&mut assets.instance_lists);
        lists.data.clear();
        lists.vertex_counts.clear();
        lists.boxes.clear();
        let mut filler = Filler {
            source,
            assets,
            instances: Self {
                data: lists.data,
                vertex_counts: lists.vertex_counts,
                boxes: lists.boxes,
                ..Self::default()
            },
            character_ids: FxHashMap::default(),
            character_count: 0,
            shaders: FxHashMap::default(),
        };
        // Most objects have one part.
        let object_count = source.scene.objects.len();
        filler.instances.data.reserve(object_count);
        filler.instances.vertex_counts.reserve(object_count);
        filler.instances.boxes.reserve(object_count);
        for object in &source.scene.objects {
            filler.add_object(object);
        }
        for path in &source.scene.coming_meshes {
            let (winding, urgency) = (Winding::AsCooked, Urgency::WhenReady);
            let assets = &mut *filler.assets;
            let coming = assets.mesh(source.gpu, source.manager, *path, None, winding, urgency);
            for part in coming.iter().flat_map(|mesh| mesh.parts.iter()) {
                assets.materials.need(part.material_index, f32::INFINITY);
                let flags = assets.materials.get(part.material_index).material_flags;
                let [level] = part.lods() else { continue };
                if flags & MATERIAL_FLAG_ALPHA_BLEND == 0 {
                    filler.instances.coming.push(RayTriangles {
                        first_vertex: part.base_vertex,
                        vertex_count: level.vertex_count,
                        first_index: level.first_index,
                        index_count: level.index_count,
                        opaque: flags & MATERIAL_FLAG_ALPHA_MASK == 0,
                    });
                }
            }
        }
        filler.instances
    }

    pub fn into_lists(self) -> InstanceLists {
        InstanceLists {
            data: self.data,
            vertex_counts: self.vertex_counts,
            boxes: self.boxes,
        }
    }

    /// Opaque surfaces with surface code of their own.
    pub fn custom_opaque(&self) -> impl Iterator<Item = &SingleDraw> {
        let singles = self.singles.iter();
        singles.filter(|draw| draw.custom_shader.is_some() && !draw.is_transparent)
    }

    /// For `transparent_runs`.
    pub fn transparent(&self) -> impl Iterator<Item = TransparentItem> {
        let singles = self.singles.iter().enumerate();
        let transparent = singles.filter(|(_, draw)| draw.is_transparent);
        transparent.map(|(place, draw)| TransparentItem {
            what: Transparent::Surface(place),
            sort_priority: 0,
            distance_squared: draw.distance_squared,
        })
    }

    /// Makes room for particles that are meshes. All are alike until the GPU gives each its place, its size and its color.
    /// Returns the first instance; those of one particle, one for each part, stand next to each other.
    pub fn add_particles(
        &mut self,
        parts: &[MeshPart],
        materials: &MaterialTable,
        particle_count: u32,
    ) -> u32 {
        let instance_of = |part: &MeshPart| {
            let material = materials.get(part.material_index);
            let is_toon = material.shading_model == ShadingModel::Toon as u32;
            GpuInstanceData {
                bounding_sphere: part.center.extend(part.radius_m).to_array(),
                first_index: part.lods[0].first_index,
                index_count: part.lods[0].index_count,
                base_vertex: part.base_vertex as i32,
                extra_vertex_base: part.extra_vertex_base,
                material_index: part.material_index,
                flags: INSTANCE_FLAG_CAST_SHADOW
                    | INSTANCE_FLAG_PARTICLE
                    | translate_flags(part.vertex_flags, &VERTEX_FLAGS)
                    | translate_flags(material.material_flags, &MATERIAL_FLAGS)
                    | if is_toon { INSTANCE_FLAG_TOON } else { 0 },
                ..Default::default()
            }
        };
        let of_one: Vec<_> = parts.iter().map(instance_of).collect();
        for instance in &of_one {
            self.has_kind[SurfaceKind::of_instance(instance.flags).index() as usize] = true;
        }
        let first = self.data.len() as u32;
        for _ in 0..particle_count {
            self.data.extend_from_slice(&of_one);
            let vertex_counts = parts.iter().map(|part| part.lods[0].vertex_count);
            self.vertex_counts.extend(vertex_counts);
        }
        self.particle_meshes.push(ParticleMeshes {
            instances: first as usize..self.data.len(),
            part_count: parts.len(),
            levels: levels_of(parts),
        });
        first
    }

    /// Points the instances with moved vertices at where the frame has room for these.
    pub fn place_deformed(&mut self, first_vertex: u32) {
        for instance in &mut self.data {
            if instance.flags & INSTANCE_FLAG_DEFORMED != 0 {
                instance.base_vertex = (first_vertex + instance.deformed_vertex_base) as i32;
            }
        }
        self.deform.place(first_vertex);
    }
}

impl Filler<'_> {
    fn add_object(&mut self, object: &SceneObject) {
        let source = self.source;
        let camera = source.camera.world_origin;
        let mut prepared = PreparedObject {
            object,
            frame: ObjectFrame::new(object, camera, source.previous_camera),
            morphs: None,
            character_id: None,
        };
        let urgency = source.scene.urgency();
        let winding = prepared.frame.winding;
        match object.shape {
            ObjectShape::Builtin { mesh, checker } => {
                let mut part = self.assets.geometry.builtin(mesh, winding);
                part.material_index = match object.material {
                    Some(path) => {
                        self.assets
                            .material(source.gpu, source.manager, path.text(), urgency)
                    }
                    None if checker => BuiltinMaterial::Checker as u32,
                    None => BuiltinMaterial::Solid as u32,
                };
                self.add_parts(&mut prepared, &[part]);
            }
            ObjectShape::Cooked(path) => {
                let drawn = self.assets.mesh(
                    source.gpu,
                    source.manager,
                    path,
                    object.material,
                    winding,
                    urgency,
                );
                if let Some(drawn) = drawn {
                    if drawn.has_morph_targets() {
                        let channels = object.morph_channels.clone();
                        let channels = source
                            .scene
                            .morph_channels
                            .get(channels.start as usize..channels.end as usize)
                            .unwrap_or_default();
                        prepared.morphs =
                            Some(self.instances.deform.add_morphs(&drawn.mesh, channels));
                    }
                    self.add_parts(&mut prepared, &drawn.parts);
                }
            }
            ObjectShape::Sea => {
                let Some(sea) = &source.scene.sea else {
                    return;
                };
                match self.assets.geometry.sea_grid(source.gpu) {
                    Ok(mut part) => {
                        part.radius_m = sea.half_extents_xz_m.length();
                        if let Some(path) = object.material {
                            part.material_index = self.assets.material(
                                source.gpu,
                                source.manager,
                                path.text(),
                                urgency,
                            );
                        }
                        self.add_parts(&mut prepared, &[part]);
                    }
                    Err(error) => log::warn!("The sea is not drawn: {error}"),
                }
            }
            ObjectShape::Snow => {
                let Some(ground) = &source.scene.snow_ground else {
                    return;
                };
                match self.assets.geometry.snow_grid(source.gpu) {
                    Ok(mut part) => {
                        part.center = snow_mesh::grid_center(ground, source.camera.world_origin);
                        part.center.y = f32::midpoint(ground.lowest_m, ground.highest_m);
                        part.radius_m = snow_mesh::grid_radius_m()
                            + 0.5 * (ground.highest_m - ground.lowest_m)
                            + source.scene.snow_depth_m;
                        self.add_parts(&mut prepared, &[part]);
                    }
                    Err(error) => log::warn!("The snow is not drawn: {error}"),
                }
            }
        }
    }

    fn add_parts(&mut self, prepared: &mut PreparedObject<'_>, parts: &[MeshPart]) {
        let Some(copies) = prepared.object.copies else {
            for part in parts {
                self.add_part(prepared, part, ITSELF);
            }
            return;
        };
        let source = self.source;
        let Some(copies) = source.scene.mesh_copies.get(copies as usize) else {
            return;
        };
        if parts.is_empty() || copies.copies.is_empty() {
            return;
        }
        let Some(first) = self.assets.mesh_copies(source.gpu, copies) else {
            return;
        };
        self.instances.has_copies_with_shadows |= prepared.object.cast_shadows;
        for group in &copies.groups {
            let count = count_seen_copies(copies, group, &prepared.frame);
            if count > 0 {
                let drawn = DrawnCopies {
                    group: Some(group),
                    first: first + group.copies.start,
                    count,
                };
                for part in parts {
                    self.add_part(prepared, part, drawn);
                }
            }
        }
    }

    fn choose_lod(
        &self,
        object: &SceneObject,
        part: &MeshPart,
        world_scale: f32,
        bounds: &Bounds,
    ) -> usize {
        if let Some(forced) = object.forced_lod {
            return (forced as usize).min(part.lod_count - 1);
        }
        let shape = self.source.camera.view_shape();
        let pixel_m = pixel_size_m(shape, self.source.picture_height, distance_to(bounds));
        let allowed_m = pixel_m / (object.lod_distance_scale.max(0.1) * world_scale);
        select_lod(part.lods(), allowed_m)
    }

    fn character_id(&mut self, object: &SceneObject) -> u32 {
        let mut next = || {
            self.character_count += 1;
            1 + (self.character_count - 1) % MAX_CHARACTER_ID
        };
        match object.character_id {
            Some(character) => *self
                .character_ids
                .entry(character)
                .or_insert_with(&mut next),
            None => next(),
        }
    }

    /// Asks for textures as sharp as the camera sees them, or a probe that looks around in this frame. Not only for what
    /// is in the picture, so that a turn of the camera never shows a blurred texture.
    fn need_textures(
        &mut self,
        object: &SceneObject,
        part: &MeshPart,
        world_scale: f32,
        bounds: &Bounds,
    ) {
        let source = self.source;
        let shape = source.camera.view_shape();
        let post = &source.scene.post_process;
        let mip_bias = if post.anti_aliasing == AntiAliasingMode::Taa {
            AVERAGED_MIP_BIAS
        } else {
            0.0
        };
        let mut pixel_m =
            pixel_size_m(shape, source.picture_height, distance_to(bounds)) * mip_bias.exp2();
        if let Some(probe) = source.captured_probe {
            let probe = probe.position.offset_from(source.camera.world_origin);
            let around_probe = Bounds {
                center: bounds.center - probe.as_vec3(),
                ..*bounds
            };
            // Its faces look a quarter turn wide.
            let texel_m =
                2.0 * distance_to(&around_probe) / post.reflection_probe_resolution as f32;
            pixel_m = pixel_m.min(texel_m);
        }
        let uv_scale = object.uv_scale.abs().min_element();
        let pixels_per_uv = part.meters_per_uv.map_or(f32::INFINITY, |meters_per_uv| {
            meters_per_uv * world_scale / (pixel_m * uv_scale)
        });
        let materials = &mut self.assets.materials;
        materials.need(part.material_index, pixels_per_uv);
    }

    #[expect(clippy::too_many_lines)]
    fn add_part(
        &mut self,
        prepared: &mut PreparedObject<'_>,
        part: &MeshPart,
        drawn: DrawnCopies<'_>,
    ) {
        let source = self.source;
        let (object, scene) = (prepared.object, source.scene);
        let material = *self.assets.materials.get(part.material_index);
        let frame = &prepared.frame;
        let (mut bounds, world_scale) = match drawn.group {
            Some(group) => (
                Bounds::of_copies(group, part, frame),
                frame.largest_scale * group.max_scale * largest_scale(&frame.copy_local_model),
            ),
            None => (Bounds::of_part(object, part, frame), frame.largest_scale),
        };
        self.need_textures(object, part, world_scale, &bounds);
        let lod_level = self.choose_lod(object, part, world_scale, &bounds);
        let lod = part.lods[lod_level];
        if lod.index_count == 0 {
            return;
        }
        let height_m = if drawn.group.is_some() {
            bounds.rest_radius_m
        } else {
            (part.center.length() + part.radius_m) * world_scale
        };
        if !object.stands_in_wind {
            bounds.radius_m += wind_reach_m(&material, scene, height_m);
        }

        let shading = PartShading::new(object, &material);
        let mut flags = object_flags(object)
            | translate_flags(part.vertex_flags, &VERTEX_FLAGS)
            | translate_flags(material.material_flags, &MATERIAL_FLAGS)
            | shading.instance_flags(&scene.toon.shading)
            | (lod_level as u32) << INSTANCE_LOD_LEVEL_SHIFT;
        let custom_shader = self.custom_shader(part.material_index);
        if custom_shader.is_some() && !shading.is_transparent {
            flags |= INSTANCE_FLAG_CUSTOM_SHADER;
        }
        if shading.is_toon || object.character_id.is_some() {
            let id = prepared
                .character_id
                .unwrap_or_else(|| self.character_id(object));
            prepared.character_id = Some(id);
        }
        if prepared.character_id.is_some() {
            flags |= INSTANCE_FLAG_CASTER_NEEDS_FRAGMENT;
        }

        let sphere = bounds.sphere();
        let mut instance = GpuInstanceData {
            camera_relative_model: columns(&prepared.frame.model),
            previous_camera_relative_model: columns(&prepared.frame.previous_model),
            bounding_sphere: sphere.to_array(),
            tint_color: object.tint_color.to_array(),
            shader_params: object.shader_params.to_array(),
            uv_scale: object.uv_scale.to_array(),
            coating: [
                object.coating.snow,
                object.coating.mud,
                object.coating.height_m,
            ],
            emission_scale: object.emission_scale.to_array(),
            first_index: lod.first_index,
            index_count: lod.index_count,
            base_vertex: part.base_vertex as i32,
            extra_vertex_base: part.extra_vertex_base,
            material_index: part.material_index,
            copy_count: drawn.count,
            first_copy: drawn.first,
            copy_local_model: columns(&prepared.frame.copy_local_model),
            ..Default::default()
        };
        if let Some(light) = object.source_of_light {
            instance.source_of_light = light;
        }
        if shading.is_toon {
            let camera = source.camera.world_origin;
            let face = object.face.as_ref();
            let [center, forward, right] = face_places(face, &prepared.frame, &bounds, camera);
            instance.face_center_and_radius = center.to_array();
            instance.face_forward = forward.to_array();
            instance.face_right = right.to_array();
        }
        instance.face_forward[3] = prepared.character_id.unwrap_or(0) as f32;

        let pose = Pose::of(object, part, scene);
        let morphs = prepared.morphs.clone().unwrap_or_default();
        if pose.is_some() || !morphs.is_empty() {
            flags |= INSTANCE_FLAG_DEFORMED;
            let casts_shadow = object.cast_shadows && !shading.is_transparent;
            if source.sight.needs(sphere, casts_shadow) {
                instance.deformed_vertex_base =
                    self.instances
                        .deform
                        .add(part, lod.vertex_count, pose, morphs);
            } else {
                // It keeps its place among the instances but draws nothing, as its vertices are not up to date.
                instance.index_count = 0;
            }
        }
        if pose.is_some() && drawn.group.is_none() && source.sight.camera.sees(sphere) {
            self.fold_cloth(object, part, &bounds, &mut instance);
        }
        let is_sea = matches!(object.shape, ObjectShape::Sea);
        let is_snow = matches!(object.shape, ObjectShape::Snow);
        if is_sea || is_snow {
            let deform = &mut self.instances.deform;
            instance.deformed_vertex_base = deform.add_room(lod.vertex_count);
            let place = if is_sea {
                &mut deform.sea_vertex_base
            } else {
                flags |= INSTANCE_FLAG_SNOW;
                &mut deform.snow_vertex_base
            };
            *place = Some(instance.deformed_vertex_base);
            flags |= INSTANCE_FLAG_DEFORMED;
        }
        instance.flags = flags;
        let keeps_shape = flags & INSTANCE_FLAG_DEFORMED == 0
            && drawn.group.is_none()
            && object.bounds_radius_m.is_none();
        let half_sides = if keeps_shape {
            let model = Mat3::from_mat4(frame.model).abs();
            let wind_m = bounds.radius_m - bounds.rest_radius_m;
            model * part.half_sides + Vec3::splat(wind_m)
        } else {
            Vec3::splat(bounds.radius_m)
        };
        let axis_box = AxisBox {
            center: bounds.center,
            half_sides: half_sides.min(Vec3::splat(bounds.radius_m)),
        };

        let instances = &mut self.instances;
        instances.triangle_count += u64::from(instance.index_count / 3) * u64::from(drawn.count);
        instances.toon_count += u32::from(shading.is_toon);
        instances.outline_count += u32::from(flags & INSTANCE_FLAG_OUTLINE != 0);
        instances.hair_count += u32::from(flags & INSTANCE_FLAG_HAIR_STENCIL != 0);
        if !shading.is_transparent {
            instances.has_kind[SurfaceKind::of_instance(flags).index() as usize] = true;
        }
        let is_face_part = shading.is_toon
            && !shading.is_transparent
            && (shading.role == PartRole::Face || shading.is_eye_or_brow());
        let draw = SingleDraw {
            instance: instances.data.len() as u32,
            is_double_sided: flags & INSTANCE_FLAG_DOUBLE_SIDED != 0,
            is_toon: shading.is_toon,
            is_transparent: shading.is_transparent,
            is_face_part,
            covers_eyes: is_face_part && shading.role != PartRole::Eye,
            opacity_through_hair: shading.opacity_through_hair(&scene.toon.shading),
            custom_shader,
            distance_squared: if is_sea {
                // What floats on the sea or flies over it is drawn on top.
                f32::MAX
            } else {
                bounds.center.dot(bounds.center)
            },
        };
        if drawn.group.is_none() && scene.selected_entity_ids.contains(&object.entity_id) {
            instances.selected.push(draw.instance);
        }
        instances.data.push(instance);
        instances.vertex_counts.push(lod.vertex_count);
        instances.boxes.push(axis_box);
        let is_single = draw.is_transparent
            || draw.is_face_part
            || draw.custom_shader.is_some()
            || draw.opacity_through_hair > 0.0;
        let is_seen = !scene.post_process.gpu_culling_enabled || source.sight.camera.sees(sphere);
        if is_single && is_seen {
            instances.singles.push(draw);
        }
    }

    fn fold_cloth(
        &mut self,
        object: &SceneObject,
        part: &MeshPart,
        bounds: &Bounds,
        instance: &mut GpuInstanceData,
    ) {
        /// A fold is about 2 cm wide.
        const FOLDS_BLUR_FROM_M: f32 = 0.005;
        const FOLDS_GONE_AT_M: f32 = 0.01;
        let source = self.source;
        let (Some(poses), Some(bones)) = (&source.scene.poses, object.bones) else {
            return;
        };
        let shape = source.camera.view_shape();
        let pixel_m = pixel_size_m(shape, source.picture_height, distance_to(bounds));
        let strength =
            ((FOLDS_GONE_AT_M - pixel_m) / (FOLDS_GONE_AT_M - FOLDS_BLUR_FROM_M)).min(1.0);
        if strength <= 0.0 {
            return;
        }
        let folds = self.assets.cloth_folds(
            source.gpu,
            source.manager,
            part.material_index,
            (poses, bones),
            source.scene.urgency(),
        );
        if let Some(folds) = folds {
            instance.cloth_folds_bindless_index = folds.texture;
            instance.cloth_fold_places_bindless_index = folds.places;
            instance.cloth_fold_strength = strength;
            instance.fabric = folds.fabric as u32;
        }
    }

    fn custom_shader(&mut self, material_index: u32) -> Option<Arc<str>> {
        let path = self.assets.materials.custom_shader(material_index)?;
        if let Some(known) = self.shaders.get(path) {
            return Some(Arc::clone(known));
        }
        let shared: Arc<str> = path.into();
        self.shaders.insert(path.to_owned(), Arc::clone(&shared));
        Some(shared)
    }
}

/// As the shaders read a copy of a mesh.
pub fn pack_mesh_copy(copy: &crate::scene::MeshCopy) -> crate::gpu_types::GpuMeshCopy {
    let Quat { x, y, z, w } = copy.rotation;
    // The shader works the last part out from the others, as a positive number.
    let sign = if w < 0.0 { -1.0 } else { 1.0 };
    crate::gpu_types::GpuMeshCopy {
        position_and_scale: copy.position.extend(copy.scale).to_array(),
        rotation_and_visible_m: [sign * x, sign * y, sign * z, copy.visible_distance_m],
    }
}

#[cfg(test)]
mod tests {
    use plana_asset::format::MAX_MESH_LODS;
    use plana_core::math::Vec2;

    use super::*;
    use crate::geometry::MorphPlace;

    fn ball(center: Vec3, radius_m: f32) -> Bounds {
        Bounds {
            center,
            radius_m,
            rest_radius_m: radius_m,
        }
    }

    #[test]
    fn a_part_with_fewer_levels_stays_at_its_coarsest() {
        let part = |index_counts: &[u32]| {
            let mut lods = [LodRange::default(); MAX_MESH_LODS];
            for (lod, &index_count) in lods.iter_mut().zip(index_counts) {
                lod.index_count = index_count;
            }
            MeshPart {
                lods,
                lod_count: index_counts.len(),
                base_vertex: 0,
                extra_vertex_base: 0,
                skin_vertex_base: 0,
                morph: MorphPlace::default(),
                vertex_flags: 0,
                material_index: 0,
                center: Vec3::ZERO,
                radius_m: 1.0,
                half_sides: Vec3::ONE,
                meters_per_uv: None,
            }
        };
        let levels = levels_of(&[part(&[90, 30, 9]), part(&[60, 6])]);
        let index_counts = levels
            .iter()
            .map(|parts| parts.iter().map(|lod| lod.index_count).collect::<Vec<_>>());
        assert_eq!(
            index_counts.collect::<Vec<_>>(),
            [[90, 60], [30, 6], [9, 6]]
        );
    }

    #[test]
    fn a_large_mesh_is_as_near_as_its_nearest_place() {
        let around_the_camera = ball(Vec3::new(30.0, -1.0, 0.0), 60.0);
        assert_eq!(distance_to(&around_the_camera), 0.0);
        let ahead = ball(Vec3::new(0.0, 0.0, 50.0), 0.5);
        assert!((distance_to(&ahead) - 49.5).abs() < 1e-4);
    }

    #[test]
    fn a_pixel_covers_more_the_farther_it_looks_and_the_fewer_there_are() {
        let is_near = |size: f32, expected: f32| (size - expected).abs() < 1e-6;
        // The view is twice as high as it is far.
        let perspective = ViewShape {
            half_slope: Vec2::splat(1.0),
            half_offset: Vec2::ZERO,
        };
        assert!(is_near(pixel_size_m(perspective, 1000, 10.0), 0.02));
        assert!(is_near(pixel_size_m(perspective, 500, 10.0), 0.04));
        assert!(is_near(pixel_size_m(perspective, 1000, 0.0), 0.0));

        let orthographic = ViewShape {
            half_slope: Vec2::ZERO,
            half_offset: Vec2::splat(5.0),
        };
        for distance_m in [10.0, 80.0] {
            assert!(is_near(pixel_size_m(orthographic, 1000, distance_m), 0.01));
        }
    }

    #[test]
    fn the_coarsest_level_within_the_allowed_error_is_drawn() {
        let levels = [0.0, 0.01, 0.04].map(|simplify_error_m| LodRange {
            simplify_error_m,
            ..LodRange::default()
        });
        for (allowed_error_m, chosen) in [(0.0, 0), (0.009, 0), (0.01, 1), (0.05, 2)] {
            assert_eq!(select_lod(&levels, allowed_error_m), chosen);
        }
        assert_eq!(select_lod(&levels[..1], 1.0), 0);
    }
}
