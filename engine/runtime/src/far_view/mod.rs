//! How the parked parts of a large level look from afar: one mesh in place of all the things of a cell, and further
//! away one for many cells. The cooker makes them from the descriptions here.

pub(crate) mod file;

use std::collections::{BTreeMap, HashMap, HashSet};

use plana_anim::components::SkinnedMesh;
use plana_asset::asset_manager::AssetManager;
use plana_asset::builtin_primitives::GRID_MATERIAL_PATH;
use plana_asset::far_mesh::{FarMeshDescription, FarMeshOrder, FarPart};
use plana_asset::format::MeshEmission;
use plana_core::math::{Mat4, Vec2, Vec4, WorldPosition};
use plana_core::string_id::StringId;
use plana_physics::ground_cover::GroundCover;
use plana_render::scene::{LightGlow, LocalLight, ObjectShape, Placement, SceneObject};
use plana_render_extract::{apply_material, describe_far_light};
use plana_world::components::{GlobalTransform, MaterialOverride, Mesh};
use plana_world::entity::EntityId;
use plana_world::world::World;

use crate::entity_bounds::{Bounds, ThingMeasure};

/// Many cells share one mesh: the side of a block and from how far it is shown. Each holds whole blocks of the one before.
const BLOCKS: [(f64, f64); 4] = [
    (256.0, 384.0),
    (512.0, 768.0),
    (1024.0, 1536.0),
    (2048.0, 3072.0),
];
/// Of the side of a block: a larger thing keeps a mesh of its own.
const LARGEST_SHARING: f64 = 0.75;
/// What the next steps of the viewer show is brought to the graphics card this long before.
const AHEAD_M: f64 = 128.0;
/// Of the distance: less than a pixel, and about two.
const ALLOWED_ERROR: f64 = 0.0007;
const LEAST_SIZE: f64 = 0.002;
/// How many times its range away a light fades out. What it lights is then a small patch of the picture.
const LIGHT_FADE_FROM: f64 = 48.0;
const LIGHT_FADE_TO: f64 = 64.0;
/// A lamp up to this size becomes a glow, which is round: about four pixels where the first parked cells are.
const LARGEST_GLOW_M: f32 = 1.0;

/// One mesh of a thing.
struct Part {
    mesh: String,
    material: Option<MaterialOverride>,
    cast_shadows: bool,
    /// Its longest side in the world.
    size_m: f64,
    place: GlobalTransform,
    mesh_to_model: Mat4,
}

/// What is the same for the whole of a merged mesh.
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
struct Look {
    cast_shadows: bool,
    shading_model: u32,
    shader_params: [u32; 4],
    uv_scale: [u32; 2],
}

/// What is drawn for a cell or a block.
#[derive(Default)]
struct Tile {
    bounds: Bounds,
    objects: Vec<SceneObject>,
}

struct Cell {
    unit: usize,
    tile: Tile,
    /// Of the things themselves.
    meshes: Vec<StringId>,
    lights: Vec<LocalLight>,
    glows: Vec<LightGlow>,
}

struct Block {
    tile: Tile,
    from_m: f64,
    cells: Vec<usize>,
    /// The same cells in finer meshes; none where the cells themselves are next.
    blocks: Vec<Block>,
}

/// Of a divided level.
#[derive(Default)]
pub(crate) struct FarView {
    cells: Vec<Cell>,
    blocks: Vec<Block>,
}

/// What a picture shows of the far parts of a level.
#[derive(Default)]
pub(crate) struct FarPicture {
    pub objects: Vec<SceneObject>,
    /// What a later picture may show.
    pub coming: Vec<StringId>,
    pub lights: Vec<LocalLight>,
    pub glows: Vec<LightGlow>,
}

impl FarPicture {
    fn draw(&mut self, tile: &Tile) {
        self.objects.extend(tile.objects.iter().cloned());
    }
    fn light(&mut self, cell: &Cell, distance_m: impl Fn(&Bounds) -> f64) {
        self.glows.extend(&cell.glows);
        for light in &cell.lights {
            let place = light.position.offset_from(WorldPosition::default());
            let ranges = distance_m(&Bounds::around(place, 0.0)) / f64::from(light.range_m);
            let share = (LIGHT_FADE_TO - ranges) / (LIGHT_FADE_TO - LIGHT_FADE_FROM);
            if share > 0.0 {
                self.lights.push(LocalLight {
                    intensity: light.intensity * share.min(1.0) as f32,
                    ..light.clone()
                });
            }
        }
    }
    fn prepare(&mut self, tile: &Tile) {
        self.coming.extend(tile.objects.iter().filter_map(mesh_of));
    }
}

pub(crate) fn mesh_of(object: &SceneObject) -> Option<StringId> {
    match object.shape {
        ObjectShape::Cooked(mesh) => Some(mesh),
        _ => None,
    }
}

/// `number` tells the objects of a level apart.
fn far_object(number: u64, shape: ObjectShape, position: WorldPosition) -> SceneObject {
    let placement = Placement {
        position,
        ..Placement::default()
    };
    let mut object = SceneObject::new(u64::MAX - number, shape, placement);
    object.stands_in_wind = true;
    object
}

impl FarView {
    /// `distance_m` is how far something is from the viewer. The things of a cell nearer than `soon_m` may come back at any
    /// time.
    pub fn show(
        &self,
        is_parked: impl Fn(usize) -> bool,
        distance_m: impl Fn(&Bounds) -> f64,
        soon_m: f64,
    ) -> FarPicture {
        let mut picture = FarPicture::default();
        let mut left: Vec<_> = self.blocks.iter().collect();
        while let Some(block) = left.pop() {
            let block_m = distance_m(&block.tile.bounds);
            let cells = || block.cells.iter().map(|&cell| &self.cells[cell]);
            if block_m > block.from_m && cells().all(|cell| is_parked(cell.unit)) {
                picture.draw(&block.tile);
                cells().for_each(|cell| picture.light(cell, &distance_m));
                if block_m < block.from_m + AHEAD_M {
                    if block.blocks.is_empty() {
                        cells().for_each(|cell| picture.prepare(&cell.tile));
                    }
                    let finer = block.blocks.iter();
                    finer.for_each(|block| picture.prepare(&block.tile));
                }
                continue;
            }
            if block_m > block.from_m - AHEAD_M {
                picture.prepare(&block.tile);
            }
            if !block.blocks.is_empty() {
                left.extend(&block.blocks);
                continue;
            }
            for cell in cells() {
                if !is_parked(cell.unit) {
                    picture.prepare(&cell.tile);
                    continue;
                }
                picture.draw(&cell.tile);
                picture.light(cell, &distance_m);
                if distance_m(&cell.tile.bounds) < soon_m {
                    picture.coming.extend(&cell.meshes);
                }
            }
        }
        picture
    }
}

/// Describes the far view of a level while it is divided.
pub(crate) struct FarViewMaker<'a> {
    world: &'a World,
    assets: &'a AssetManager,
    view: FarView,
    parts: Vec<Vec<Part>>,
    order: FarMeshOrder,
    object_count: u64,
    lamps: HashMap<String, Option<(f32, MeshEmission)>>,
}

impl<'a> FarViewMaker<'a> {
    pub fn new(world: &'a World, assets: &'a AssetManager, scene: &str) -> Self {
        Self {
            world,
            assets,
            view: FarView::default(),
            parts: Vec::new(),
            order: FarMeshOrder {
                key_start: format!("{scene}/far/"),
                ..FarMeshOrder::default()
            },
            object_count: 0,
            lamps: HashMap::new(),
        }
    }

    pub fn add_unit(
        &mut self,
        unit: usize,
        bounds: Bounds,
        entities: &[EntityId],
        measure: &mut ThingMeasure,
    ) {
        let mut parts = Vec::new();
        // The same scene gives the same description, whichever entities were there before it.
        let mut entities = entities.to_vec();
        entities.sort_by_cached_key(|&entity| self.world.entities().uuid(entity));
        let mut lights = Vec::new();
        let mut glows = Vec::new();
        let mut lamps = HashSet::new();
        let world = self.world;
        for &entity in &entities {
            let measure_lamp = |mesh: &str| self.measure_lamp(mesh, measure);
            let far = describe_far_light(world, entity, LARGEST_GLOW_M, measure_lamp);
            let Some(far) = far else {
                continue;
            };
            lights.extend(far.light);
            glows.extend(far.glow);
            lamps.extend(far.source);
        }
        for entity in entities {
            if !lamps.contains(&entity) {
                self.list_parts(entity, measure, &mut parts);
            }
        }
        if parts.is_empty() && lights.is_empty() {
            return;
        }
        let mut meshes: Vec<_> = parts.iter().map(|it| StringId::new(&it.mesh)).collect();
        meshes.sort_unstable_by_key(|mesh| mesh.text());
        meshes.dedup();
        let seen_from_m = crate::streaming::STILL_IN_M;
        let tile = self.make_tile(bounds, &parts.iter().collect::<Vec<_>>(), seen_from_m);
        self.view.cells.push(Cell {
            unit,
            tile,
            meshes,
            lights,
            glows,
        });
        self.parts.push(parts);
    }

    /// The longest side of a mesh and what it gives off, if it does.
    fn measure_lamp(
        &mut self,
        mesh: &str,
        measure: &mut ThingMeasure,
    ) -> Option<(f32, MeshEmission)> {
        if let Some(known) = self.lamps.get(mesh) {
            return *known;
        }
        let size = measure.mesh_size(mesh);
        let lamp = size.zip(self.assets.read_mesh_emission(mesh));
        let lamp = lamp.map(|(size, emission)| (size.max_element() as f32, emission));
        self.lamps.insert(mesh.to_owned(), lamp);
        lamp
    }

    fn list_parts(&self, entity: EntityId, measure: &mut ThingMeasure, parts: &mut Vec<Part>) {
        let world = self.world;
        let (Some(place), Some(mesh)) = (
            world.get::<GlobalTransform>(entity),
            world.get::<Mesh>(entity),
        ) else {
            return;
        };
        let path = mesh.mesh_asset_path.as_deref();
        let Some(path) = path.filter(|_| world.is_shown(entity)) else {
            return;
        };
        let model = self.assets.cooked_model(path);
        let has_bones = model.as_ref().is_some_and(|it| it.skeleton_path.is_some());
        if has_bones || world.has::<SkinnedMesh>(entity) || world.has::<GroundCover>(entity) {
            return;
        }
        let mut add = |path: &str, mesh_to_model: Mat4| {
            let Some(size) = measure.mesh_size(path) else {
                return;
            };
            let scale = place.scale.abs() * mesh_to_model.to_scale_rotation_translation().0.abs();
            parts.push(Part {
                mesh: path.to_owned(),
                material: world.get::<MaterialOverride>(entity).cloned(),
                cast_shadows: mesh.cast_shadows,
                size_m: (size * f64::from(scale.max_element())).max_element(),
                place: place.clone(),
                mesh_to_model,
            });
        };
        match model.filter(|model| !model.nodes.is_empty()) {
            Some(model) => {
                for node in &model.nodes {
                    if let Some(path) = node.mesh_path.as_deref() {
                        add(path, node.local_to_model);
                    }
                }
            }
            None => add(path, Mat4::IDENTITY),
        }
    }

    pub fn finish(mut self) -> (FarView, FarMeshOrder) {
        let all_parts = std::mem::take(&mut self.parts);
        let bounds = self.view.cells.iter().map(|cell| cell.tile.bounds);
        let level = bounds.reduce(Bounds::joined_with).unwrap_or_default();
        let level_m = (level.max - level.min).length();
        let shown_inside = BLOCKS.iter().filter(|(_, from_m)| *from_m < level_m);
        for (index, &(side_m, from_m)) in shown_inside.enumerate() {
            // Of a block one cell tells the place of all: they share the larger square too.
            let cells = &self.view.cells;
            let place = |cell: usize| place_in_blocks(cell, &cells[cell].tile.bounds, side_m);
            let mut together: BTreeMap<_, (Vec<usize>, Vec<Block>)> = BTreeMap::new();
            for block in std::mem::take(&mut self.view.blocks) {
                let (cells, blocks) = together.entry(place(block.cells[0])).or_default();
                cells.extend(&block.cells);
                blocks.push(block);
            }
            if index == 0 {
                for cell in 0..cells.len() {
                    together.entry(place(cell)).or_default().0.push(cell);
                }
            }
            for (cells, blocks) in together.into_values() {
                let bounds = cells.iter().map(|&cell| self.view.cells[cell].tile.bounds);
                let bounds = bounds.reduce(Bounds::joined_with).unwrap_or_default();
                let parts: Vec<_> = cells.iter().flat_map(|&cell| &all_parts[cell]).collect();
                let tile = self.make_tile(bounds, &parts, from_m);
                self.view.blocks.push(Block {
                    tile,
                    from_m,
                    cells,
                    blocks,
                });
            }
        }
        (self.view, self.order)
    }

    fn make_tile(&mut self, bounds: Bounds, parts: &[&Part], seen_from_m: f64) -> Tile {
        let center = WorldPosition::default() + bounds.center();
        let mut by_look: BTreeMap<Look, Vec<&Part>> = BTreeMap::new();
        for part in parts {
            if part.size_m >= seen_from_m * LEAST_SIZE {
                by_look.entry(part.look()).or_default().push(part);
            }
        }
        let mut tile = Tile {
            bounds,
            objects: Vec::new(),
        };
        for parts in by_look.into_values() {
            let mut description = FarMeshDescription {
                allowed_error_m: (seen_from_m * ALLOWED_ERROR) as f32,
                ..FarMeshDescription::default()
            };
            let mut meshes = BTreeMap::new();
            let mut materials = BTreeMap::new();
            for part in &parts {
                part.describe(center, &mut description, &mut meshes, &mut materials);
            }
            let hash = description.hash(|mesh| {
                let file = self.assets.cooked_path(mesh);
                let file = file.as_deref().unwrap_or(mesh);
                file.rsplit('/').next().unwrap_or(file).to_owned()
            });
            let key = format!("{}{hash}", self.order.key_start);
            self.object_count += 1;
            let shape = ObjectShape::Cooked(StringId::new(&key));
            let mut object = far_object(self.object_count, shape, center);
            apply_material(parts[0].material.as_ref(), &mut object);
            object.cast_shadows = parts[0].cast_shadows;
            object.material = None;
            object.tint_color = Vec4::ONE;
            object.uv_scale = parts[0].instance_uv_scale();
            tile.objects.push(object);
            self.order.all_keys.push(key.clone());
            self.order.wanted.push((key, description));
        }
        tile
    }
}

/// The square of a cell among blocks of this side, and a number of its own where it shares none.
fn place_in_blocks(cell: usize, bounds: &Bounds, side_m: f64) -> (i64, i64, usize) {
    let center = bounds.center();
    let square = |coordinate: f64| (coordinate / side_m).floor() as i64;
    let size = bounds.max - bounds.min;
    let is_alone = size.x.max(size.z) > LARGEST_SHARING * side_m;
    let own = if is_alone { cell + 1 } else { 0 };
    (square(center.x), square(center.z), own)
}

impl Part {
    fn material_path(&self) -> Option<&str> {
        let path = self.material.as_ref()?.material_asset_path.as_ref()?;
        Some(path.as_str())
    }

    /// The shader of the grid lays it out in the world by this, so vertices cannot hold it.
    fn instance_uv_scale(&self) -> Vec2 {
        let material = self.material.as_ref();
        let grid = material.filter(|_| self.material_path() == Some(GRID_MATERIAL_PATH));
        grid.map_or(Vec2::ONE, |material| material.uv_scale)
    }

    fn look(&self) -> Look {
        let material = self.material.as_ref();
        let params = material.map_or(Vec4::ZERO, |material| material.shader_params);
        Look {
            cast_shadows: self.cast_shadows,
            shading_model: material.map_or(0, |material| material.shading_model as u32),
            shader_params: params.to_array().map(f32::to_bits),
            uv_scale: self.instance_uv_scale().to_array().map(f32::to_bits),
        }
    }

    fn describe<'a>(
        &'a self,
        center: WorldPosition,
        description: &mut FarMeshDescription,
        meshes: &mut BTreeMap<&'a str, u32>,
        materials: &mut BTreeMap<&'a str, u32>,
    ) {
        let mesh = *meshes.entry(&self.mesh).or_insert_with(|| {
            description.meshes.push(self.mesh.clone());
            description.meshes.len() as u32 - 1
        });
        let material = self.material_path().map(|path| {
            *materials.entry(path).or_insert_with(|| {
                description.materials.push(path.to_owned());
                description.materials.len() as u32 - 1
            })
        });
        let place = Placement {
            position: self.place.position,
            rotation: self.place.rotation,
            scale: self.place.scale,
        };
        let own = self.material.as_ref();
        let uv_scale = own.map_or(Vec2::ONE, |material| material.uv_scale);
        description.parts.push(FarPart {
            mesh,
            material,
            tint: own.map_or(Vec4::ONE, |material| material.tint_color),
            uv_scale: uv_scale / self.instance_uv_scale(),
            to_far_mesh: place.camera_relative(center) * self.mesh_to_model,
        });
    }
}
