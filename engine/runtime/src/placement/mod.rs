//! Whether a thing floats or stands inside another one, for those who place it without seeing it.

mod rays;

use std::collections::{BTreeMap, BTreeSet};
use std::slice;

use plana_asset::asset_manager::AssetManager;
use plana_asset::mesh_geometry::MeshGeometry;
use plana_asset::terrain::{Terrain, is_terrain};
use plana_core::math::{DVec3, WorldPosition};
use plana_physics::character::CharacterMovement;
use plana_physics::components::{BodyMotionKind, RigidBody};
use plana_physics::ground_cover::GroundCover;
use plana_world::components::{GlobalTransform, Mesh};
use plana_world::entity::EntityId;
use plana_world::world::World;

use crate::entity_bounds::{Bounds, measure_entities};
use rays::{
    Contact, TOLERANCE_M, Triangle, crosses_rays_of, find_lowest_points, inflate,
    measure_height_above, overlap, overlap_along,
};

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Overlap {
    pub other: EntityId,
    /// The shortest move along one axis of the world that takes the checked thing out of the other one.
    pub way_out_m: DVec3,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Floating {
    Above { below: EntityId, height_m: f64 },
    AboveNothing,
}

/// How a thing stands among the others.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Placement {
    pub floating: Option<Floating>,
    /// The deepest first.
    pub overlaps: Vec<Overlap>,
}

struct Part {
    entity: EntityId,
    bounds: Bounds,
}

/// What hangs together under one entity without a parent.
struct Thing {
    parts: Vec<Part>,
    bounds: Bounds,
}

fn find_top(world: &World, entity: EntityId) -> EntityId {
    let mut top = entity;
    while let Some(parent) = world.parent_of(top) {
        top = parent;
    }
    top
}

/// Every drawn thing by its top, without the ground and without those that have a skinned part: a skinned mesh is not in the pose it shows.
fn collect_things(world: &World, assets: &AssetManager) -> BTreeMap<EntityId, Thing> {
    let mut things = BTreeMap::<_, Thing>::new();
    let mut skinned = BTreeSet::new();
    for (entity, mesh) in &world.query::<(EntityId, &Mesh)>() {
        if world.has::<GroundCover>(entity) || !world.is_shown(entity) {
            continue;
        }
        let path = mesh.mesh_asset_path.as_deref();
        if path.is_some_and(is_terrain) {
            continue;
        }
        let top = find_top(world, entity);
        let model = path.and_then(|path| assets.cooked_model(path));
        if model.is_some_and(|model| model.skeleton_path.is_some()) {
            skinned.insert(top);
            continue;
        }
        let Some(bounds) = measure_entities(world, assets, slice::from_ref(&entity)) else {
            continue;
        };
        let part = Part { entity, bounds };
        things
            .entry(top)
            .and_modify(|thing| thing.bounds = thing.bounds.joined_with(bounds))
            .or_insert_with(|| Thing {
                parts: Vec::new(),
                bounds,
            })
            .parts
            .push(part);
    }
    things.retain(|top, _| !skinned.contains(top));
    things
}

struct Ground {
    entity: EntityId,
    place: GlobalTransform,
    terrain: Terrain,
}

fn collect_grounds(world: &World, assets: &AssetManager) -> Vec<Ground> {
    let mut grounds = Vec::new();
    for (entity, mesh, place) in &world.query::<(EntityId, &Mesh, &GlobalTransform)>() {
        let path = mesh.mesh_asset_path.as_deref();
        let path = path.filter(|path| is_terrain(path) && world.is_shown(entity));
        let Some(terrain) = path.and_then(|path| Terrain::load(assets, path)) else {
            continue;
        };
        terrain.wait();
        if terrain.loaded().next().is_some() {
            grounds.push(Ground {
                entity,
                place: place.clone(),
                terrain,
            });
        }
    }
    grounds
}

/// How a thing stands on a terrain. On a slope a part of it is always in the ground or above it, so it is buried only
/// when all of its foot is.
struct Stand {
    /// `None` beside the terrain.
    height_m: Option<f64>,
    buried_m: Option<f64>,
}

impl Ground {
    /// Below zero under the ground, `None` beside the terrain.
    fn height_above_m(&self, point: DVec3) -> Option<f64> {
        let place = &self.place;
        let from_origin = (WorldPosition::default() + point).offset_from(place.position);
        let local = place.rotation.conjugate() * from_origin.as_vec3() / place.scale;
        let surface = self.terrain.nearest_to(local)?;
        Some(f64::from((local.y - surface.height_m) * place.scale.y))
    }

    fn measure_stand(&self, triangles: &[Triangle]) -> Stand {
        let corners = triangles.as_flattened().iter();
        let heights = corners.filter_map(|&corner| self.height_above_m(corner));
        let lowest = find_lowest_points(triangles);
        let foot_m = lowest.first().map_or(0.0, |lowest| lowest.y + TOLERANCE_M);
        let foot = lowest.iter().filter(|point| point.y <= foot_m);
        let highest_m = foot
            .map(|&point| self.height_above_m(point).unwrap_or(f64::INFINITY))
            .fold(f64::NEG_INFINITY, f64::max);
        Stand {
            height_m: heights.reduce(f64::min),
            buried_m: (highest_m < -TOLERANCE_M).then_some(-highest_m),
        }
    }
}

/// Walls that meet in a corner overlap by exactly the thickness of one of them, and only at an end.
fn is_corner_joint(a: &Bounds, b: &Bounds, way_out_m: DVec3) -> bool {
    const FLUSH_M: f64 = 0.001;
    const MOST_SHARED: f64 = 0.5;
    let sizes = [a.max - a.min, b.max - b.min];
    let shared = a.max.min(b.max) - a.min.max(b.min);
    let volume = |size: DVec3| size.x * size.y * size.z;
    let way_m = way_out_m.length();
    let is_flush = (0..3).filter(|&axis| way_out_m[axis] != 0.0).any(|axis| {
        sizes
            .iter()
            .any(|size| (way_m - size[axis]).abs() < FLUSH_M)
    });
    is_flush
        && sizes
            .iter()
            .all(|&size| volume(shared) < MOST_SHARED * volume(size))
}

fn falls_by_itself(world: &World, top: EntityId) -> bool {
    let falls = world.get::<RigidBody>(top).is_some_and(|body| {
        body.enabled && body.motion_kind == BodyMotionKind::Dynamic && body.gravity_scale > 0.0
    });
    falls || world.has::<CharacterMovement>(top)
}

/// Checks the thing that the entity belongs to, on the triangles that are drawn. It floats when it touches nothing at
/// all; what physics lets fall never does.
pub fn check_placement(world: &World, assets: &AssetManager, entity: EntityId) -> Placement {
    let mut placement = Placement::default();
    let top = find_top(world, entity);
    let mut things = collect_things(world, assets);
    let Some(checked) = things.remove(&top) else {
        return placement;
    };
    let is_touching = add_overlaps(world, assets, &checked, &things, &mut placement);
    // What stands on a floor can be in a cellar.
    if !is_touching {
        find_floating(world, assets, (top, &checked), &things, &mut placement);
    }
    placement
}

/// Returns whether the thing touches any other.
fn add_overlaps(
    world: &World,
    assets: &AssetManager,
    checked: &Thing,
    others: &BTreeMap<EntityId, Thing>,
    placement: &mut Placement,
) -> bool {
    let around = inflate(&checked.bounds);
    let mut is_touching = false;
    for (&other, thing) in others {
        let other_around = inflate(&thing.bounds);
        if !overlap(&around, &other_around) {
            continue;
        }
        let shared = Bounds {
            min: around.min.max(other_around.min),
            max: around.max.min(other_around.max),
        };
        let contact = Contact::measure(
            &checked.triangles_in(world, assets, &shared),
            &thing.triangles_in(world, assets, &shared),
            &shared,
        );
        is_touching |= contact.touches;
        if let Some(way_out_m) = contact.way_out_m
            && !is_corner_joint(&checked.bounds, &thing.bounds, way_out_m)
        {
            placement.overlaps.push(Overlap { other, way_out_m });
        }
    }
    let depth_m = |overlap: &Overlap| overlap.way_out_m.length();
    placement
        .overlaps
        .sort_by(|a, b| depth_m(b).total_cmp(&depth_m(a)));
    is_touching
}

/// For a thing that touches no other. It may still stand on or in a terrain.
fn find_floating(
    world: &World,
    assets: &AssetManager,
    (top, checked): (EntityId, &Thing),
    others: &BTreeMap<EntityId, Thing>,
    placement: &mut Placement,
) {
    let around = inflate(&checked.bounds);
    let triangles = checked.triangles_in(world, assets, &around);
    let mut nearest: Option<(EntityId, f64)> = None;
    let mut consider = |below, height_m| {
        if nearest.is_none_or(|(_, nearest_m)| height_m < nearest_m) {
            nearest = Some((below, height_m));
        }
    };
    let mut is_something_lower = false;
    for ground in collect_grounds(world, assets) {
        let stand = ground.measure_stand(&triangles);
        if let Some(buried_m) = stand.buried_m {
            placement.overlaps.push(Overlap {
                other: ground.entity,
                way_out_m: DVec3::new(0.0, buried_m, 0.0),
            });
        }
        if let Some(height_m) = stand.height_m {
            if height_m <= TOLERANCE_M {
                return;
            }
            consider(ground.entity, height_m);
        }
        is_something_lower = true;
    }
    if falls_by_itself(world, top) {
        return;
    }
    let mut under = around;
    for (&other, thing) in others {
        if thing.bounds.min.y >= checked.bounds.min.y {
            continue;
        }
        under.min.y = under.min.y.min(thing.bounds.min.y);
        is_something_lower |= thing.bounds.max.y <= checked.bounds.min.y + TOLERANCE_M;
        if ![0, 2]
            .into_iter()
            .all(|axis| overlap_along(&around, &thing.bounds, axis))
        {
            continue;
        }
        let below = thing.triangles_in(world, assets, &under);
        if let Some(height_m) = measure_height_above(&triangles, &below, &checked.bounds) {
            consider(other, height_m);
        }
    }
    // The first floor of a scene has nothing lower either.
    placement.floating = match nearest {
        Some((below, height_m)) => Some(Floating::Above { below, height_m }),
        None => is_something_lower.then_some(Floating::AboveNothing),
    };
}

impl Thing {
    /// Those that a ray through the area can meet.
    fn triangles_in(&self, world: &World, assets: &AssetManager, area: &Bounds) -> Vec<Triangle> {
        let mut triangles = Vec::new();
        for part in self.parts.iter().filter(|part| overlap(&part.bounds, area)) {
            let place = world.expect::<GlobalTransform>(part.entity);
            let mesh = world.expect::<Mesh>(part.entity);
            let geometry = MeshGeometry::load(
                Some(assets),
                mesh.mesh_asset_path.as_deref().unwrap_or_default(),
            );
            let to_world =
                |local| (place.transform_point3(local)).offset_from(WorldPosition::default());
            let corners: Vec<_> = geometry.positions.iter().copied().map(to_world).collect();
            let is_mirrored = place.scale.x * place.scale.y * place.scale.z < 0.0;
            let (indices, _) = geometry.indices.as_chunks::<3>();
            for indices in indices {
                let corner = |index: u32| corners.get(index as usize).copied();
                let [Some(a), Some(b), Some(c)] = indices.map(corner) else {
                    continue;
                };
                let triangle = if is_mirrored { [a, c, b] } else { [a, b, c] };
                if crosses_rays_of(area, &triangle) {
                    triangles.push(triangle);
                }
            }
        }
        triangles
    }
}
