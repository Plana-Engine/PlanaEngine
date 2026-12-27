//! Boxes around entities, to put them in front of a camera.

use plana_asset::asset_manager::AssetManager;
use plana_asset::builtin_primitives::build_builtin_mesh;
use plana_asset::mesh;
use plana_core::angle::{Degrees, Radians};
use plana_core::math::{DVec3, Mat4, Vec3, WorldPosition};
use plana_world::components::{GlobalTransform, Mesh, Transform};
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

/// The box around every visible mesh of the entities, skinned ones in their bind pose; loads meshes that are not loaded
/// yet. A mesh that cannot be read counts as a box of 1 m, and so does the first entity with a place when none has a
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
        let corners = local.corners();
        let corners = corners.map(|corner| as_vector(place.transform_point3(corner.as_vec3())));
        let drawn = Bounds::of_points(corners);
        bounds = bounds.into_iter().chain(drawn).reduce(Bounds::joined_with);
    }
    bounds.or(first_place.map(|place| Bounds::around(place, 0.5)))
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
    // The bones place a skinned mesh, and not its node.
    let is_skinned = model.skeleton_path.is_some();
    let parts = model.nodes.iter().filter_map(|node| {
        let to_model = if is_skinned {
            &Mat4::IDENTITY
        } else {
            &node.local_to_model
        };
        measure_cooked_mesh(assets, node.mesh_path.as_deref()?, to_model)
    });
    parts.reduce(Bounds::joined_with)
}

fn measure_cooked_mesh(assets: &AssetManager, path: &str, to_model: &Mat4) -> Option<Bounds> {
    let lease = assets.load_now::<mesh::Mesh>(path);
    let header = &lease.get()?.header;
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
