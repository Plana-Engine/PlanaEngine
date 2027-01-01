//! What other modules ask the bodies: rays, shapes swept or held against them, the closest point, the ground to walk on.

use std::collections::{BTreeMap, BTreeSet};

use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_world::SystemParam;
use plana_world::entity::EntityId;
use plana_world::world::params::Res;
use plana_world::world::{Entities, World};
use rapier3d_f64::parry::query::ShapeCastOptions;
use rapier3d_f64::prelude::{
    Collider, ColliderHandle, Pose, QueryPipeline, Ray, Real, RigidBody, RigidBodyType,
    SharedShape, Vector,
};

use crate::components::BodyMotionKind;
use crate::convert::{point, pose, position_of, vector};
use crate::far_bodies::StandingFar;
use crate::layers::{LayerMask, Layers};
use crate::physics_world::PhysicsWorld;
use crate::shapes::append_triangles;
use crate::surface::SurfaceType;
use crate::tag::Tag;
use crate::walker::Presence;

/// Which kinds of bodies a query finds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct MotionMask(u8);
impl MotionMask {
    pub const ALL: Self = Self(0b111);
    pub const STATIC: Self = Self::of(BodyMotionKind::Static);
    pub const DYNAMIC: Self = Self::of(BodyMotionKind::Dynamic);
    /// What physics does not push around.
    pub const STATIC_AND_KINEMATIC: Self =
        Self(Self::STATIC.0 | Self::of(BodyMotionKind::Kinematic).0);
    pub const KINEMATIC_AND_DYNAMIC: Self =
        Self(Self::DYNAMIC.0 | Self::of(BodyMotionKind::Kinematic).0);

    pub const fn of(motion: BodyMotionKind) -> Self {
        Self(1 << motion as u8)
    }
}
impl Default for MotionMask {
    fn default() -> Self {
        Self::ALL
    }
}

/// What a query finds: everything but sensors by default.
#[derive(Clone, Copy, Debug, Default)]
pub struct PhysicsQueryFilter<'a> {
    pub layers: LayerMask,
    pub motions: MotionMask,
    pub include_sensors: bool,
    pub ignore: &'a [EntityId],
}

#[derive(Clone, Copy, Debug)]
pub struct Raycast<'a> {
    pub origin: WorldPosition,
    /// Of any length.
    pub direction: Vec3,
    pub max_distance_m: f64,
    pub filter: PhysicsQueryFilter<'a>,
}
impl Default for Raycast<'_> {
    fn default() -> Self {
        Self {
            origin: WorldPosition::default(),
            direction: Vec3::NEG_Y,
            max_distance_m: 1000.0,
            filter: PhysicsQueryFilter::default(),
        }
    }
}
impl<'a> Raycast<'a> {
    /// A ray that ends `stop_short_m` before `to`, so what stands at `to` does not block it. A ray without length hits
    /// nothing.
    pub fn between(
        from: WorldPosition,
        to: WorldPosition,
        stop_short_m: f64,
        filter: PhysicsQueryFilter<'a>,
    ) -> Self {
        let offset = to.offset_from(from);
        Self {
            origin: from,
            direction: offset.as_vec3(),
            max_distance_m: offset.length() - stop_short_m,
            filter,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct RaycastHit {
    pub entity: EntityId,
    pub position: WorldPosition,
    pub normal: Vec3,
    pub distance_m: f64,
    pub surface: SurfaceType,
    pub layer: StringId,
    pub is_sensor: bool,
}

/// The shape of a sweep or an overlap. Capsules stand along Y.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum ProbeShape {
    Sphere { radius_m: f32 },
    Capsule { radius_m: f32, half_height_m: f32 },
    Box { half_extents_m: Vec3 },
}

/// A shape moved along a straight line until it touches something.
#[derive(Clone, Copy, Debug)]
pub struct ShapeSweep<'a> {
    pub shape: ProbeShape,
    pub rotation: Quat,
    pub start: WorldPosition,
    pub end: WorldPosition,
    pub filter: PhysicsQueryFilter<'a>,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SweepHit {
    pub entity: EntityId,
    /// The middle of the shape when it touches.
    pub center: WorldPosition,
    pub contact_point: WorldPosition,
    /// Of what was hit, towards the shape.
    pub normal: Vec3,
    /// Of the way from start to end.
    pub fraction: f64,
    pub surface: SurfaceType,
    pub layer: StringId,
    pub is_sensor: bool,
}

/// A shape held against the world.
#[derive(Clone, Copy, Debug)]
pub struct ShapeOverlap<'a> {
    pub shape: ProbeShape,
    pub rotation: Quat,
    pub center: WorldPosition,
    pub filter: PhysicsQueryFilter<'a>,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct OverlapHit {
    pub entity: EntityId,
    /// The deepest one on the body.
    pub contact_point: WorldPosition,
    /// Of the body, towards the shape: the way out.
    pub penetration_normal: Vec3,
    pub penetration_depth_m: f32,
    pub surface: SurfaceType,
    pub layer: StringId,
    pub is_sensor: bool,
}

pub(crate) type PlacedShape = (SharedShape, Pose);

/// The shapes of everything that stands still. Their triangles can be made on another thread.
pub struct StandingShapes {
    /// What the triangles count from.
    pub origin: WorldPosition,
    /// In the order of the ids of their entities, which is the same in every run.
    shapes: Vec<(Uuid, PlacedShape)>,
    far: StandingFar,
}
impl StandingShapes {
    /// Also those of what is out of the world, which can take a while.
    #[must_use]
    pub fn with_far(mut self) -> Self {
        self.shapes
            .extend(std::mem::take(&mut self.far).list_shapes());
        self.shapes.sort_by_key(|(entity, _)| *entity);
        self
    }
    pub fn triangles(&self) -> Vec<[Vec3; 3]> {
        self.list_triangles(self.shapes.iter())
    }
    /// Of some that `over_squares` found.
    pub fn triangles_of(&self, shapes: &[usize]) -> Vec<[Vec3; 3]> {
        self.list_triangles(shapes.iter().map(|&index| &self.shapes[index]))
    }
    fn list_triangles<'a>(
        &self,
        shapes: impl Iterator<Item = &'a (Uuid, PlacedShape)>,
    ) -> Vec<[Vec3; 3]> {
        let origin = point(self.origin);
        let mut triangles = Vec::new();
        for (_, (shape, place)) in shapes {
            append_triangles(shape, place, origin, &mut triangles);
        }
        triangles
    }

    /// The shapes over each square of the ground, by its column and row from the origin, those in a border around it
    /// included. `None` when there are more than so many squares.
    pub fn over_squares(
        &self,
        size_m: f32,
        border_m: f32,
        max_squares: usize,
    ) -> Option<BTreeMap<(i32, i32), Vec<usize>>> {
        let origin = point(self.origin);
        let index_of = |value: f64| (value / f64::from(size_m)).floor() as i32;
        let mut squares: BTreeMap<_, Vec<usize>> = BTreeMap::new();
        for (index, (_, (shape, place))) in self.shapes.iter().enumerate() {
            let bounds = shape.compute_aabb(place);
            let border = Vector::splat(border_m.into());
            let (low, high) = (bounds.mins - origin - border, bounds.maxs - origin + border);
            for z in index_of(low.z)..=index_of(high.z) {
                for x in index_of(low.x)..=index_of(high.x) {
                    squares.entry((x, z)).or_default().push(index);
                    if squares.len() > max_squares {
                        return None;
                    }
                }
            }
        }
        Some(squares)
    }
}
/// The origin is on a coarse grid, so that it stays the same when a level is built again.
const NAVIGATION_ORIGIN_GRID_M: f64 = 1024.0;

const MAX_RAY_LENGTH_M: f64 = 1.0e6;
const MAX_SWEEP_M: f64 = 1.0e5;

/// The bodies of the last physics tick, without those of entities that are gone since. Rays, sweeps and overlaps also
/// meet the still bodies of a large level that are out of the world for now; links to those resolve to nothing.
#[derive(SystemParam)]
pub struct Physics<'w> {
    entities: &'w Entities,
    physics: Res<'w, PhysicsWorld>,
}

/// A body that a query found.
struct Found {
    entity: EntityId,
    surface: SurfaceType,
    layer: StringId,
    is_sensor: bool,
}

fn with_colliders<T>(
    world: &PhysicsWorld,
    finds: &dyn Fn(&Collider) -> bool,
    ask: impl FnOnce(QueryPipeline) -> T,
) -> T {
    let finds = |_: ColliderHandle, collider: &Collider| finds(collider);
    let filter = rapier3d_f64::prelude::QueryFilter::new().predicate(&finds);
    ask(world.rapier().query_pipeline_with_filter(filter))
}

/// A body of several shapes is met once.
fn keep_first_of_each<T>(hits: &mut Vec<T>, entity_of: impl Fn(&T) -> EntityId) {
    let mut seen = BTreeSet::new();
    hits.retain(|hit| seen.insert(entity_of(hit)));
}

impl<'w> Physics<'w> {
    /// Outside systems. `None` for a world without physics.
    pub fn of(world: &'w World) -> Option<Self> {
        Some(Self::new(world.entities(), world.resource()?))
    }

    pub(crate) fn new(entities: &'w Entities, physics: &'w PhysicsWorld) -> Self {
        let physics = physics.into();
        Self { entities, physics }
    }

    /// For what an entity's own body answers: its velocity, its limbs.
    pub fn world(&self) -> &PhysicsWorld {
        &self.physics
    }

    fn finds(
        &self,
        world: &PhysicsWorld,
        filter: &PhysicsQueryFilter,
        collider: &Collider,
    ) -> bool {
        let layers = LayerMask(collider.collision_groups().memberships.bits());
        if !collider.is_enabled()
            || !filter.layers.overlaps(layers)
            || (collider.is_sensor() && !filter.include_sensors)
        {
            return false;
        }
        let body = collider.parent().map(|body| &world.rapier().bodies[body]);
        let motion = match body.map(RigidBody::body_type) {
            Some(RigidBodyType::Dynamic) => MotionMask::DYNAMIC,
            Some(RigidBodyType::Fixed) | None => MotionMask::STATIC,
            Some(_) => MotionMask::of(BodyMotionKind::Kinematic),
        };
        let entity = Tag::of(collider).entity;
        filter.motions.0 & motion.0 != 0
            && (self.entities.is_alive(entity)
                || (!std::ptr::eq(world, &raw const *self.physics)
                    && self.entities.uuid_with_parked(entity).is_some()))
            && !filter.ignore.contains(&entity)
    }

    /// Something else than physics moves it, so it is nothing to bump into.
    fn is_held_character(&self, collider: &Collider) -> bool {
        let layers = LayerMask(collider.collision_groups().memberships.bits());
        let characters = &self.physics.simulation.characters;
        layers == LayerMask::of(Layers::CHARACTER)
            && (characters.get(&Tag::of(collider).entity))
                .is_some_and(|character| character.presence == Presence::Held)
    }

    fn with_pipeline<T>(
        &self,
        world: &PhysicsWorld,
        filter: &PhysicsQueryFilter,
        ask: impl FnOnce(QueryPipeline) -> T,
    ) -> T {
        let finds = |collider: &Collider| {
            self.finds(world, filter, collider) && !self.is_held_character(collider)
        };
        with_colliders(world, &finds, ask)
    }

    /// The nearest of what is in the world and what is far. `ask` finds something no further than the length it is given,
    /// and tells how far that is.
    fn find_closest<T>(
        &self,
        (way, half_size, length): (&Ray, Vector, Real),
        ask: impl Fn(&PhysicsWorld, Real) -> Option<(Real, T)>,
    ) -> Option<T> {
        let mut closest = ask(&self.physics, length);
        for (enter, part) in self.physics.far.list_along(way, half_size, length) {
            let least = closest.as_ref().map_or(length, |(least, _)| *least);
            if enter > least {
                break;
            }
            let found = ask(self.physics.far_part(part), least);
            if found
                .as_ref()
                .is_some_and(|(at, _)| *at < least || closest.is_none())
            {
                closest = found;
            }
        }
        closest.map(|(_, found)| found)
    }

    /// What is in the world, and what is far on that way.
    fn list_worlds_along(
        &self,
        way: &Ray,
        half_size: Vector,
        length: Real,
    ) -> impl Iterator<Item = &PhysicsWorld> {
        let far = self.physics.far.list_along(way, half_size, length);
        let far = far.into_iter().map(|(_, part)| self.physics.far_part(part));
        std::iter::once(&*self.physics).chain(far)
    }

    /// The moving bodies that a sensor touches, in order.
    pub(crate) fn find_inside(&self, sensor: EntityId, layers: LayerMask) -> Vec<EntityId> {
        // What a sensor on a character looks for is around it, not the character itself.
        let itself = [sensor];
        let sensors: Vec<_> = self.physics.sensors_of(sensor).collect();
        if sensors.is_empty() {
            return Vec::new();
        }
        let filter = PhysicsQueryFilter {
            layers,
            motions: MotionMask::KINEMATIC_AND_DYNAMIC,
            ignore: &itself,
            ..PhysicsQueryFilter::default()
        };
        let finds = |collider: &Collider| self.finds(&self.physics, &filter, collider);
        let mut inside: Vec<_> = with_colliders(&self.physics, &finds, |bodies| {
            (sensors.iter())
                .flat_map(|sensor| bodies.intersect_shape(*sensor.position(), sensor.shape()))
                .map(|(_, collider)| Tag::of(collider).entity)
                .collect()
        });
        inside.sort_unstable();
        inside.dedup();
        inside
    }

    fn found(&self, collider: &Collider) -> Found {
        let tag = Tag::of(collider);
        let layer = collider
            .collision_groups()
            .memberships
            .bits()
            .trailing_zeros();
        Found {
            entity: tag.entity,
            surface: tag.surface,
            layer: self.physics.layers().name_of(layer as u8),
            is_sensor: collider.is_sensor(),
        }
    }

    pub fn raycast_closest(&self, query: &Raycast) -> Option<RaycastHit> {
        let (ray, length) = ray_of(query)?;
        self.find_closest((&ray, Vector::ZERO, length), |world, length| {
            self.with_pipeline(world, &query.filter, |bodies| {
                let (collider, hit) = bodies.cast_ray_and_get_normal(&ray, length, true)?;
                let collider = &bodies.colliders[collider];
                let hit = self.raycast_hit(collider, &ray, hit.time_of_impact, hit.normal);
                Some((hit.distance_m, hit))
            })
        })
    }

    /// The first point of every body on the ray, the closest first.
    pub fn raycast_all(&self, query: &Raycast) -> Vec<RaycastHit> {
        let Some((ray, length)) = ray_of(query) else {
            return Vec::new();
        };
        let mut hits = Vec::new();
        for world in self.list_worlds_along(&ray, Vector::ZERO, length) {
            self.with_pipeline(world, &query.filter, |bodies| {
                let met = bodies.intersect_ray(ray, length, true);
                hits.extend(met.map(|(_, collider, hit)| {
                    self.raycast_hit(collider, &ray, hit.time_of_impact, hit.normal)
                }));
            });
        }
        hits.sort_by(|a, b| (a.distance_m.total_cmp(&b.distance_m)).then(a.entity.cmp(&b.entity)));
        keep_first_of_each(&mut hits, |hit| hit.entity);
        hits
    }

    fn raycast_hit(
        &self,
        collider: &Collider,
        ray: &Ray,
        distance_m: Real,
        normal: Vector,
    ) -> RaycastHit {
        // A ray that begins in a solid body has no normal.
        let normal = normal.try_normalize().unwrap_or(-ray.dir);
        let found = self.found(collider);
        RaycastHit {
            entity: found.entity,
            position: position_of(ray.point_at(distance_m)),
            normal: normal.as_vec3(),
            distance_m,
            surface: found.surface,
            layer: found.layer,
            is_sensor: found.is_sensor,
        }
    }

    pub fn sweep_closest(&self, query: &ShapeSweep) -> Option<SweepHit> {
        let sweep = Sweep::new(query)?;
        let (way, half_size) = sweep.way();
        self.find_closest((&way, half_size, 1.0), |world, _| {
            self.with_pipeline(world, &query.filter, |bodies| {
                let (collider, hit) = bodies.cast_shape(
                    &sweep.start,
                    sweep.displacement,
                    &*sweep.shape,
                    Sweep::options(),
                )?;
                let contact = (hit.time_of_impact, hit.witness1, hit.normal1);
                let hit = self.sweep_hit(&bodies.colliders[collider], &sweep, contact);
                Some((hit.fraction, hit))
            })
        })
    }

    /// Where the shape first touches each body on its way, the closest first.
    pub fn sweep_all(&self, query: &ShapeSweep) -> Vec<SweepHit> {
        let Some(sweep) = Sweep::new(query) else {
            return Vec::new();
        };
        let end = Pose::from_parts(
            sweep.start.translation + sweep.displacement,
            sweep.start.rotation,
        );
        let bounds = sweep.shape.compute_swept_aabb(&sweep.start, &end);
        let (way, half_size) = sweep.way();
        let mut hits = Vec::new();
        for world in self.list_worlds_along(&way, half_size, 1.0) {
            self.with_pipeline(world, &query.filter, |bodies| {
                let touch = |(_, collider): (_, &Collider)| {
                    let pose = collider.position();
                    let hit = bodies.dispatcher.cast_shapes(
                        &pose.inv_mul(&sweep.start),
                        pose.rotation.inverse() * sweep.displacement,
                        collider.shape(),
                        &*sweep.shape,
                        Sweep::options(),
                    );
                    let hit = hit.ok().flatten()?;
                    let point = pose.transform_point(hit.witness1);
                    let contact = (hit.time_of_impact, point, pose.rotation * hit.normal1);
                    Some(self.sweep_hit(collider, &sweep, contact))
                };
                hits.extend(bodies.intersect_aabb_conservative(bounds).filter_map(touch));
            });
        }
        hits.sort_by(|a: &SweepHit, b| {
            a.fraction
                .total_cmp(&b.fraction)
                .then(a.entity.cmp(&b.entity))
        });
        keep_first_of_each(&mut hits, |hit| hit.entity);
        hits
    }

    fn sweep_hit(
        &self,
        collider: &Collider,
        sweep: &Sweep,
        (fraction, point, normal): (Real, Vector, Vector),
    ) -> SweepHit {
        let found = self.found(collider);
        SweepHit {
            entity: found.entity,
            center: position_of(sweep.start.translation + sweep.displacement * fraction),
            contact_point: position_of(point),
            normal: normal.try_normalize().unwrap_or(Vector::Y).as_vec3(),
            fraction,
            surface: found.surface,
            layer: found.layer,
            is_sensor: found.is_sensor,
        }
    }

    /// Every body that the shape touches, in the order of the entities.
    pub fn overlap(&self, query: &ShapeOverlap) -> Vec<OverlapHit> {
        let Some(shape) = shape_of(&query.shape).filter(|_| is_finite(query.center)) else {
            return Vec::new();
        };
        let probe = pose(query.center, query.rotation);
        let bounds = shape.compute_aabb(&probe);
        let far = self.physics.far.list_in(bounds);
        let far = far.map(|part| self.physics.far_part(part));
        let mut hits = Vec::new();
        for world in std::iter::once(&*self.physics).chain(far) {
            self.with_pipeline(world, &query.filter, |bodies| {
                let touch = |(_, collider): (_, &Collider)| {
                    let pose = collider.position();
                    let to_probe = pose.inv_mul(&probe);
                    let contact =
                        bodies
                            .dispatcher
                            .contact(&to_probe, collider.shape(), &*shape, 0.0);
                    let contact = contact.ok().flatten()?;
                    let found = self.found(collider);
                    Some(OverlapHit {
                        entity: found.entity,
                        contact_point: position_of(pose.transform_point(contact.point1)),
                        penetration_normal: (pose.rotation * contact.normal1).as_vec3(),
                        penetration_depth_m: -contact.dist as f32,
                        surface: found.surface,
                        layer: found.layer,
                        is_sensor: found.is_sensor,
                    })
                };
                hits.extend(bodies.intersect_aabb_conservative(bounds).filter_map(touch));
            });
        }
        hits.sort_by(|a: &OverlapHit, b| {
            let deeper_first = b.penetration_depth_m.total_cmp(&a.penetration_depth_m);
            a.entity.cmp(&b.entity).then(deeper_first)
        });
        hits.dedup_by_key(|hit| hit.entity);
        hits
    }

    /// The point of the entity's body closest to `from`, or `from` itself inside a solid one. `None` without a body.
    pub fn find_closest_point(
        &self,
        entity: EntityId,
        from: WorldPosition,
    ) -> Option<WorldPosition> {
        let from = Some(point(from)).filter(|from| from.is_finite())?;
        let colliders = self.physics.colliders_of(entity);
        let points = colliders.map(|collider| {
            let closest = collider
                .shape()
                .project_point(collider.position(), from, true);
            closest.point
        });
        let distance = |at: &Vector| at.distance_squared(from);
        let nearest = points.min_by(|a, b| distance(a).total_cmp(&distance(b)))?;
        Some(position_of(nearest))
    }

    /// The triangles of every body that stands still and blocks.
    /// Without an `origin` it is near their middle.
    pub fn collect_standing_shapes(&self, origin: Option<WorldPosition>) -> StandingShapes {
        let mut standing = self.collect_unsorted(origin);
        standing.shapes.sort_by_key(|(entity, _)| *entity);
        standing
    }
    /// With what is out of the world so near to these places. Only `with_far` makes that and puts all in their order.
    pub fn collect_standing_shapes_around(
        &self,
        origin: Option<WorldPosition>,
        places: &[(WorldPosition, f64)],
    ) -> StandingShapes {
        let places = places.iter();
        let places: Vec<_> = places
            .map(|&(place, reach_m)| (point(place), reach_m))
            .collect();
        StandingShapes {
            far: self.physics.standing_far(&places),
            ..self.collect_unsorted(origin)
        }
    }
    fn collect_unsorted(&self, origin: Option<WorldPosition>) -> StandingShapes {
        let colliders = self.physics.standing_colliders();
        let shapes = colliders.filter_map(|collider| {
            let entity = Tag::of(collider).entity;
            let shape = (collider.shared_shape().clone(), *collider.position());
            (self.entities.is_alive(entity)).then(|| (self.entities.expect_uuid(entity), shape))
        });
        let shapes: Vec<_> = shapes.collect();
        let middle = || {
            let places = shapes.iter();
            let places = places.map(|(_, (shape, place))| shape.compute_aabb(place).center());
            let ends = places.map(|at| (at, at));
            let (low, high) = ends.reduce(|a, b| (a.0.min(b.0), a.1.max(b.1)))?;
            let grid = NAVIGATION_ORIGIN_GRID_M;
            Some(position_of(((low + high) * 0.5 / grid).round() * grid))
        };
        StandingShapes {
            origin: origin.or_else(middle).unwrap_or_default(),
            shapes,
            far: StandingFar::default(),
        }
    }
}

fn is_finite(position: WorldPosition) -> bool {
    point(position).is_finite()
}

fn ray_of(query: &Raycast) -> Option<(Ray, Real)> {
    let direction = vector(query.direction).try_normalize()?;
    // Not true for NaN either.
    let is_usable = query.max_distance_m > 0.0 && is_finite(query.origin);
    is_usable.then(|| {
        let ray = Ray::new(point(query.origin), direction);
        (ray, query.max_distance_m.min(MAX_RAY_LENGTH_M))
    })
}

/// `None` for a size that is not finite.
fn shape_of(probe: &ProbeShape) -> Option<SharedShape> {
    const LARGEST_M: f32 = 1000.0;
    let size = |value: f32| Real::from(value.clamp(0.005, LARGEST_M));
    match *probe {
        ProbeShape::Sphere { radius_m } => radius_m
            .is_finite()
            .then(|| SharedShape::ball(size(radius_m))),
        ProbeShape::Capsule {
            radius_m,
            half_height_m,
        } => (radius_m.is_finite() && half_height_m.is_finite())
            .then(|| SharedShape::capsule_y(size(half_height_m), size(radius_m))),
        ProbeShape::Box {
            half_extents_m: half,
        } => half
            .is_finite()
            .then(|| SharedShape::cuboid(size(half.x), size(half.y), size(half.z))),
    }
}

/// A sweep as Rapier takes it, over a time of 1.
struct Sweep {
    shape: SharedShape,
    start: Pose,
    displacement: Vector,
}
impl Sweep {
    fn new(query: &ShapeSweep) -> Option<Self> {
        let shape = shape_of(&query.shape)?;
        (is_finite(query.start) && is_finite(query.end)).then(|| Self {
            shape,
            start: pose(query.start, query.rotation),
            displacement: (point(query.end) - point(query.start))
                .clamp(Vector::splat(-MAX_SWEEP_M), Vector::splat(MAX_SWEEP_M)),
        })
    }
    /// That of its middle, and half the size of the box around it.
    fn way(&self) -> (Ray, Vector) {
        let bounds = self.shape.compute_aabb(&self.start);
        (
            Ray::new(bounds.center(), self.displacement),
            bounds.half_extents(),
        )
    }
    fn options() -> ShapeCastOptions {
        ShapeCastOptions::with_max_time_of_impact(1.0)
    }
}
