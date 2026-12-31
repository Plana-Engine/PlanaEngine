//! Boxes around entities, to put them in front of a camera and to divide a level.

use std::collections::HashMap;

use plana_asset::asset_manager::AssetManager;
use plana_asset::builtin_primitives::build_builtin_mesh;
use plana_core::angle::{Degrees, Radians};
use plana_core::math::{DVec3, Mat3, Mat4, Vec3, WorldPosition};
use plana_physics::components::{Collider, ColliderShapeKind};
use plana_physics::ground_cover::{GroundCover, GroundCoverRuntime};
use plana_world::components::{GlobalTransform, Mesh, PointLight, RectLight, SpotLight, Transform};
use plana_world::entity::EntityId;
use plana_world::world::World;

const LEAST_FRAMED_RADIUS_M: f64 = 0.05;
const FRAME_MARGIN: f64 = 1.05;

/// A box along the axes of the world.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Bounds {
    pub min: DVec3,
    pub max: DVec3,
}

impl Bounds {
    pub fn around(center: DVec3, half_size_m: f64) -> Self {
        let half = DVec3::splat(half_size_m);
        Self {
            min: center - half,
            max: center + half,
        }
    }
    pub fn center(&self) -> DVec3 {
        (self.min + self.max) * 0.5
    }
    pub fn radius_m(&self) -> f64 {
        (self.max - self.min).length() * 0.5
    }
    #[must_use]
    pub fn joined_with(self, other: Self) -> Self {
        Self {
            min: self.min.min(other.min),
            max: self.max.max(other.max),
        }
    }
    #[must_use]
    pub fn moved_by(self, offset: DVec3) -> Self {
        Self {
            min: self.min + offset,
            max: self.max + offset,
        }
    }
    /// The box along the axes of the world around this one, which is in the space of `place`.
    fn in_world(&self, place: &GlobalTransform) -> Option<Self> {
        let corners = self.corners();
        Self::of_points(corners.map(|corner| as_vector(place.transform_point3(corner.as_vec3()))))
    }
    fn of_points(points: impl IntoIterator<Item = DVec3>) -> Option<Self> {
        let boxes = points.into_iter().map(|point| Self::around(point, 0.0));
        boxes.reduce(Self::joined_with)
    }
    fn corners(&self) -> [DVec3; 8] {
        let Self { min, max } = *self;
        std::array::from_fn(|corner| {
            let pick = |bit, least, most| if corner & bit == 0 { least } else { most };
            DVec3::new(
                pick(1, min.x, max.x),
                pick(2, min.y, max.y),
                pick(4, min.z, max.z),
            )
        })
    }
}

fn as_vector(position: WorldPosition) -> DVec3 {
    position.offset_from(WorldPosition::default())
}

/// The box around every visible mesh of the entities, skinned ones in their bind pose. A mesh that cannot be read counts as a box of 1 m, and so does the first entity with a place when none has a
/// mesh.
pub fn measure_entities(
    world: &World,
    assets: &AssetManager,
    entities: &[EntityId],
) -> Option<Bounds> {
    let mut first_place = None;
    let mut bounds: Option<Bounds> = None;
    for &entity in entities {
        let Some(place) = world.get::<GlobalTransform>(entity) else {
            continue;
        };
        first_place.get_or_insert(as_vector(place.position));
        let Some(mesh) = world.get::<Mesh>(entity) else {
            continue;
        };
        if !world.is_shown(entity) {
            continue;
        }
        let path = mesh.mesh_asset_path.as_deref();
        let local = path
            .and_then(|path| measure_mesh(assets, path))
            .unwrap_or(Bounds::around(DVec3::ZERO, 0.5));
        let drawn = local.in_world(place);
        bounds = bounds.into_iter().chain(drawn).reduce(Bounds::joined_with);
    }
    bounds.or(first_place.map(|place| Bounds::around(place, 0.5)))
}

/// Measures things for as far as they matter: what is seen of them, what they block and what they light.
pub(crate) struct ThingMeasure<'a> {
    assets: &'a AssetManager,
    meshes: HashMap<String, Option<Bounds>>,
}

impl<'a> ThingMeasure<'a> {
    pub fn new(assets: &'a AssetManager) -> Self {
        Self {
            assets,
            meshes: HashMap::new(),
        }
    }

    fn mesh(&mut self, path: &str) -> Option<Bounds> {
        if let Some(known) = self.meshes.get(path) {
            return *known;
        }
        let measured = measure_mesh(self.assets, path);
        self.meshes.insert(path.to_owned(), measured);
        measured
    }

    /// Along the axes of the mesh.
    pub fn mesh_size(&mut self, path: &str) -> Option<DVec3> {
        let bounds = self.mesh(path)?;
        Some(bounds.max - bounds.min)
    }

    fn collider(&mut self, collider: &Collider) -> Option<Bounds> {
        let half = match collider.shape {
            ColliderShapeKind::Box => collider.half_extents_m.as_dvec3(),
            ColliderShapeKind::Sphere => DVec3::splat(collider.radius_m.into()),
            ColliderShapeKind::Capsule => {
                let radius_m = f64::from(collider.radius_m);
                let half_height_m = radius_m + f64::from(collider.cylinder_half_height_m);
                DVec3::new(radius_m, half_height_m, radius_m)
            }
            ColliderShapeKind::Mesh => return self.mesh(collider.mesh_asset_path.as_deref()?),
        };
        let center = collider.local_offset_m.as_dvec3();
        let turned = Mat3::from_quat(collider.local_rotation);
        let axes = [turned.x_axis, turned.y_axis, turned.z_axis].map(|axis| axis.abs().as_dvec3());
        let half = axes[0] * half.x + axes[1] * half.y + axes[2] * half.z;
        Some(Bounds {
            min: center - half,
            max: center + half,
        })
    }

    /// What is seen of it and what it blocks.
    fn solid(&mut self, world: &World, entity: EntityId) -> Option<Bounds> {
        let place = world.get::<GlobalTransform>(entity)?;
        let mesh = world.get::<Mesh>(entity);
        let mesh = mesh.and_then(|mesh| self.mesh(mesh.mesh_asset_path.as_deref()?));
        let collider = world.get::<Collider>(entity);
        let collider = collider.and_then(|collider| self.collider(collider));
        let cover = world.get::<GroundCover>(entity);
        let cover = cover.zip(world.get::<GroundCoverRuntime>(entity));
        let cover = cover.map(|(cover, runtime)| {
            let area = cover.area(runtime);
            Bounds {
                min: DVec3::new(area.min_m.x.into(), 0.0, area.min_m.y.into()),
                max: DVec3::new(area.max_m.x.into(), 0.0, area.max_m.y.into()),
            }
        });
        let local = [mesh, collider, cover].into_iter().flatten();
        let placed = local.filter_map(|local| local.in_world(place));
        placed.reduce(Bounds::joined_with)
    }

    /// Without what it lights. A thing without a size is a small box around its `place`.
    pub fn measure_solid(&mut self, world: &World, place: DVec3, entities: &[EntityId]) -> Bounds {
        let solid = entities
            .iter()
            .filter_map(|&entity| self.solid(world, entity));
        let solid = solid.reduce(Bounds::joined_with);
        solid.unwrap_or(Bounds::around(place, 0.5))
    }

    /// A thing without a size is a small box around its `place`.
    pub fn measure(&mut self, world: &World, place: DVec3, entities: &[EntityId]) -> Bounds {
        let bounds_of = |&entity: &EntityId| {
            let point = world.get::<PointLight>(entity).map(|light| light.range_m);
            let spot = world.get::<SpotLight>(entity).map(|light| light.range_m);
            let area = world.get::<RectLight>(entity).map(|light| light.range_m);
            let center = world.get::<GlobalTransform>(entity);
            let center = center.map(|place| as_vector(place.position));
            let ranges = [point, spot, area].into_iter().flatten();
            let lit = ranges.filter_map(|range_m| Some(Bounds::around(center?, range_m.into())));
            let solid = self.solid(world, entity).into_iter();
            solid.chain(lit).reduce(Bounds::joined_with)
        };
        let bounds = entities.iter().filter_map(bounds_of);
        let bounds = bounds.reduce(Bounds::joined_with);
        bounds.unwrap_or(Bounds::around(place, 0.5))
    }
}

fn measure_mesh(assets: &AssetManager, path: &str) -> Option<Bounds> {
    if let Some(primitive) = build_builtin_mesh(path) {
        let corners = primitive.vertices.iter();
        return Bounds::of_points(corners.map(|vertex| vertex.position.as_dvec3()));
    }
    let model = assets.cooked_model(path);
    let Some(model) = model.filter(|model| !model.nodes.is_empty()) else {
        return measure_cooked_mesh(assets, path, &Mat4::IDENTITY);
    };
    let parts = model.nodes.iter().filter_map(|node| {
        measure_cooked_mesh(assets, node.mesh_path.as_deref()?, &node.local_to_model)
    });
    parts.reduce(Bounds::joined_with)
}

fn measure_cooked_mesh(assets: &AssetManager, path: &str, to_model: &Mat4) -> Option<Bounds> {
    let header = assets.read_mesh_header(path)?;
    let corner = |[x, y, z]: [f32; 3]| Vec3::new(x, y, z).as_dvec3();
    let as_drawn = Bounds {
        min: corner(header.bounds_min),
        max: corner(header.bounds_max),
    };
    let corners = as_drawn.corners();
    Bounds::of_points(corners.map(|corner| to_model.transform_point3(corner.as_vec3()).as_dvec3()))
}

/// Where a camera with this field of view sees the whole box, from that side of it.
pub fn frame_bounds(bounds: &Bounds, from_direction: DVec3, fov_y: Degrees) -> Transform {
    let half_fov_rad = f64::from(Radians::from(fov_y).0) * 0.5;
    let radius_m = bounds.radius_m().max(LEAST_FRAMED_RADIUS_M);
    let distance_m = radius_m / half_fov_rad.sin() * FRAME_MARGIN;
    let center = WorldPosition::default() + bounds.center();
    let mut view = Transform {
        position: center + from_direction.normalize() * distance_m,
        ..Transform::default()
    };
    view.look_at(center, Vec3::Y);
    view
}
