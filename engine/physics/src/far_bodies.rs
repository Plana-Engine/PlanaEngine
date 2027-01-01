//! The still bodies of the parts of a level that are out of the world. Nothing bumps into them, but queries meet them as
//! if they were there. They are made for a query that comes near, or before that in the background.

use std::collections::BTreeMap;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::{Arc, OnceLock};

use plana_core::background;
use plana_core::math::DVec3;
use plana_core::uuid::Uuid;
use plana_world::components::{Mesh, Transform};
use plana_world::entity::EntityId;
use plana_world::pool::Component;
use plana_world::world::ParkedEntities;
use rapier3d_f64::parry::bounding_volume::{Aabb, BoundingVolume};
use rapier3d_f64::parry::partitioning::{Bvh, BvhNode};
use rapier3d_f64::prelude::{Ray, Real, Vector};

use crate::breakable::BreakableRuntime;
use crate::breakable_step::BreakableParts;
use crate::components::{Collider, LockedAxes, RigidBody, Sensor};
use crate::physics_world::PhysicsWorld;
use crate::queries::PlacedShape;
use crate::shapes::ColliderShape;
use crate::systems::{has_body, read_wanted};
use crate::tag::Tag;

/// Reads the values of a part. `None` when the disk fails.
pub type ReadParked = Arc<dyn Fn() -> Option<Arc<ParkedEntities>> + Send + Sync>;

/// The bodies this near to a viewer are made ahead, and let go of past the second distance.
const READY_M: Real = 1024.0;
const LET_GO_M: Real = 1152.0;
/// Who walks far away looks around in every tick: what a query met stays as long after it.
const KEPT_FOR_TICKS: u64 = 600;
/// So few begin in a tick that the background has room for what the level needs next.
const MOST_MADE_AHEAD: usize = 8;
/// Things of a part can have been pushed a little out of it.
const MARGIN_M: Real = 2.0;

struct Made {
    /// With nothing but these bodies.
    world: PhysicsWorld,
    /// Those that a change on disk can make outdated.
    of_meshes: Vec<ColliderShape>,
    standing: Vec<(Uuid, PlacedShape)>,
}

#[derive(Default)]
struct Making {
    made: OnceLock<Made>,
    is_begun: AtomicBool,
    /// By the ticks of `FarBodies`.
    asked_at: AtomicU64,
}

#[derive(Clone)]
struct FarPart {
    bounds: Aabb,
    read: ReadParked,
}

/// Parts that another thread can make, as they are now.
#[derive(Default)]
pub(crate) struct StandingFar {
    /// With what it takes to make those that are not made yet.
    parts: Vec<(Arc<Making>, Option<(PhysicsWorld, ReadParked)>)>,
}
impl StandingFar {
    /// Waits for a thread that is at it already.
    pub fn list_shapes(self) -> Vec<(Uuid, PlacedShape)> {
        let mut shapes = Vec::new();
        for (making, needed) in self.parts {
            let made = making.made.get_or_init(|| {
                let (world, read) = needed.expect("what is made stays so");
                make(world, &read)
            });
            shapes.extend_from_slice(&made.standing);
        }
        shapes
    }
}

#[derive(Default)]
pub(crate) struct FarBodies {
    tree: Arc<Bvh>,
    parts: Arc<BTreeMap<u32, FarPart>>,
    /// Of each part, once it is asked for the first time.
    making: OnceLock<BTreeMap<u32, Arc<Making>>>,
    /// Those that are back in the world, until their bodies are too.
    leaving: Vec<u32>,
    ticks: u64,
}

/// A snapshot has none of the bodies that were made, or it would hold those of all that the game passed.
impl Clone for FarBodies {
    fn clone(&self) -> Self {
        Self {
            tree: self.tree.clone(),
            parts: self.parts.clone(),
            making: OnceLock::new(),
            leaving: self.leaving.clone(),
            ticks: 0,
        }
    }
}

fn by_entity<T: Component>(parked: &ParkedEntities) -> BTreeMap<EntityId, &T> {
    let values = parked.values_of::<T>().iter();
    values.map(|(entity, value)| (*entity, value)).collect()
}

fn make(mut world: PhysicsWorld, read: &ReadParked) -> Made {
    let Some(parked) = read() else {
        return Made {
            world,
            of_meshes: Vec::new(),
            standing: Vec::new(),
        };
    };
    let transforms = by_entity::<Transform>(&parked);
    let bodies = by_entity::<RigidBody>(&parked);
    let locked = by_entity::<LockedAxes>(&parked);
    let sensors = by_entity::<Sensor>(&parked);
    let meshes = by_entity::<Mesh>(&parked);
    let breakables = by_entity::<BreakableRuntime>(&parked);
    let surfaces = world.surfaces().clone();
    for (entity, collider) in parked.values_of::<Collider>() {
        let entity = *entity;
        let body = bodies.get(&entity).copied();
        let Some(transform) = transforms.get(&entity).filter(|_| has_body(collider, body)) else {
            continue;
        };
        let locked = locked.get(&entity).copied();
        let parts = (collider, body, locked, sensors.contains_key(&entity));
        let wanted = read_wanted(parts, world.layers(), &surfaces, false, false);
        let broken = breakables.get(&entity);
        if let Some(runtime) = broken.filter(|it| !it.loose_pieces.is_empty()) {
            let mesh = meshes.get(&entity);
            // Nobody sees what falls there.
            let _ = world.follow_breakable(BreakableParts {
                entity,
                mesh: mesh.and_then(|mesh| mesh.mesh_asset_path.as_ref()),
                runtime,
                transform,
                tag: Tag {
                    entity,
                    surface: collider.surface,
                },
                wanted,
            });
        } else {
            let (simulation, _, mut shapes) = world.parts();
            simulation.add_body(entity, transform, collider, wanted, None, &mut shapes);
        }
    }
    let bodies = world.simulation.bodies.values();
    let of_meshes = bodies.filter(|body| body.shape.has_meshes());
    let of_meshes = of_meshes.map(|body| body.shape.clone()).collect();
    let uuids: BTreeMap<_, _> = parked.with_uuids().iter().copied().collect();
    let standing = world.standing_colliders().map(|collider| {
        let shape = (collider.shared_shape().clone(), *collider.position());
        (uuids[&Tag::of(collider).entity], shape)
    });
    let standing = standing.collect();
    Made {
        world,
        of_meshes,
        standing,
    }
}

impl FarBodies {
    fn making(&self) -> &BTreeMap<u32, Arc<Making>> {
        self.making.get_or_init(|| {
            let parts = self.parts.keys();
            parts.map(|&part| (part, Arc::default())).collect()
        })
    }
    fn begin_making(&self, part: u32) -> &Arc<Making> {
        let making = &self.making()[&part];
        making.is_begun.store(true, Ordering::Relaxed);
        making.asked_at.store(self.ticks, Ordering::Relaxed);
        making
    }
    fn remake(&mut self, is_wrong: impl Fn(&FarPart, &Making) -> bool) {
        let parts = &self.parts;
        for (part, making) in self.making.get_mut().into_iter().flatten() {
            if is_wrong(&parts[part], making) {
                *making = Arc::default();
            }
        }
    }
    pub fn remake_all(&mut self) {
        self.making.take();
    }
    pub fn remake_outdated(&mut self) {
        self.remake(|_, making| {
            let made = making.made.get();
            made.is_some_and(|made| made.of_meshes.iter().any(ColliderShape::is_outdated))
        });
    }
    fn insert(&mut self, number: u32, part: FarPart) {
        self.leaving.retain(|&leaving| leaving != number);
        Arc::make_mut(&mut self.tree).insert(part.bounds, number);
        Arc::make_mut(&mut self.parts).insert(number, part);
        if let Some(making) = self.making.get_mut() {
            making.insert(number, Arc::default());
        }
    }

    /// The bodies of what came back are there now.
    pub fn let_go_of_leaving(&mut self) {
        for part in std::mem::take(&mut self.leaving) {
            Arc::make_mut(&mut self.parts).remove(&part);
            if let Some(making) = self.making.get_mut() {
                making.remove(&part);
            }
            Arc::make_mut(&mut self.tree).remove(part);
        }
    }

    fn list(&self, may_be_in: impl Fn(&Aabb) -> bool) -> impl Iterator<Item = u32> {
        self.tree
            .leaves(move |node: &BvhNode| may_be_in(&node.aabb()))
    }
    /// Those that a box may touch.
    pub fn list_in(&self, bounds: Aabb) -> impl Iterator<Item = u32> {
        self.list(move |part| part.intersects(&bounds))
    }
    /// Those that a box with half this size may meet on its way, by where it does, the first first.
    pub fn list_along(&self, way: &Ray, half_size: Vector, length: Real) -> Vec<(Real, u32)> {
        let enter = |bounds: &Aabb| {
            let around = Aabb::new(bounds.mins - half_size, bounds.maxs + half_size);
            around.clip_ray_parameters(way).and_then(|(from, to)| {
                let from = from.max(0.0);
                (from <= to.min(length)).then_some(from)
            })
        };
        let met = self.list(|bounds| enter(bounds).is_some());
        let mut met: Vec<_> = met
            .filter_map(|part| Some((enter(&self.parts[&part].bounds)?, part)))
            .collect();
        met.sort_by(|a, b| a.0.total_cmp(&b.0).then(a.1.cmp(&b.1)));
        met
    }
}

/// What the level tells of its parts, by numbers of its own.
impl PhysicsWorld {
    /// `bounds` are the lowest and the highest corner.
    pub fn add_far_part(&mut self, part: u32, bounds: [DVec3; 2], read: ReadParked) {
        let [low, high] = bounds.map(|corner| Vector::new(corner.x, corner.y, corner.z));
        let bounds = Aabb::new(low, high).loosened(MARGIN_M);
        self.far.insert(part, FarPart { bounds, read });
    }
    pub fn has_far_part(&self, part: u32) -> bool {
        self.far.parts.contains_key(&part) && !self.far.leaving.contains(&part)
    }
    /// For the same values from another place.
    pub fn read_far_part_from(&mut self, part: u32, read: ReadParked) {
        if let Some(part) = Arc::make_mut(&mut self.far.parts).get_mut(&part) {
            part.read = read;
        }
    }
    /// For what is back in the world. Queries go on to meet it here until the next tick of the physics has its bodies.
    pub fn remove_far_part(&mut self, part: u32) {
        if self.has_far_part(part) {
            self.far.leaving.push(part);
        }
    }

    /// Makes the bodies around the viewers in the background. What a query finds never depends on it.
    pub fn make_far_ahead(&mut self, viewers: &[DVec3]) {
        let viewers: Vec<_> = viewers
            .iter()
            .map(|place| Vector::new(place.x, place.y, place.z))
            .collect();
        let distance_m = |part: &FarPart| {
            let distances = viewers.iter().map(|viewer| {
                let nearest = viewer.clamp(part.bounds.mins, part.bounds.maxs);
                nearest.distance(*viewer)
            });
            distances.fold(Real::MAX, Real::min)
        };
        let is_begun = |making: &Making| making.is_begun.load(Ordering::Relaxed);
        self.far.ticks += 1;
        let ticks = self.far.ticks;
        let is_forgotten = |making: &Making| {
            let asked_at = making.asked_at.load(Ordering::Relaxed);
            is_begun(making) && ticks > asked_at + KEPT_FOR_TICKS
        };
        self.far
            .remake(|part, making| is_forgotten(making) && distance_m(part) > LET_GO_M);
        let parts = self.far.parts.iter().zip(self.far.making().values());
        let missing =
            parts.filter(|((_, part), making)| !is_begun(making) && distance_m(part) < READY_M);
        for ((_, part), making) in missing.take(MOST_MADE_AHEAD) {
            making.is_begun.store(true, Ordering::Relaxed);
            let (world, read, making) = (self.new_beside(), part.read.clone(), making.clone());
            background::spawn("physics.make_far_bodies", move || {
                making.made.get_or_init(|| make(world, &read));
            });
        }
    }

    /// The parts with something so near to these places, seen from above.
    pub(crate) fn standing_far(&self, around: &[(Vector, Real)]) -> StandingFar {
        let is_near = |(_, part): &(&u32, &FarPart)| {
            around.iter().any(|(place, reach_m)| {
                let nearest = place.clamp(part.bounds.mins, part.bounds.maxs) - *place;
                nearest.x.hypot(nearest.z) <= *reach_m
            })
        };
        let near = self.far.parts.iter().filter(is_near);
        let parts = near.map(|(&number, part)| {
            let making = self.far.begin_making(number).clone();
            let is_made = making.made.get().is_some();
            let needed = (!is_made).then(|| (self.new_beside(), part.read.clone()));
            (making, needed)
        });
        StandingFar {
            parts: parts.collect(),
        }
    }

    /// Waits for a thread that is at it already.
    pub(crate) fn far_part(&self, part: u32) -> &Self {
        let read = &self.far.parts[&part].read;
        let making = self.far.begin_making(part);
        let made = making.made.get_or_init(|| make(self.new_beside(), read));
        &made.world
    }
}
