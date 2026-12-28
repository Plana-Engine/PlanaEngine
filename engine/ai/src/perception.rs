//! Sight and hearing.

use plana_core::angle::Degrees;
use plana_core::math::{DVec3, Vec3, WorldPosition};
use plana_physics::queries::{Physics, PhysicsQueryFilter, Raycast};
use plana_world::components::GlobalTransform;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::world::params::Taker;
use plana_world::world::{Entities, Request};
use plana_world::{Component, Reflect};

use crate::AiKey;

/// Lets the entity see and hear
#[derive(Clone, Debug, Reflect, Component)]
pub struct Perception {
    /// How far it sees
    #[field(default = 15.0, at_least = 0.0)]
    pub sight_range_m: f32,
    /// Half the width of its sight cone around its forward
    #[field(default = Degrees(45.0))]
    pub sight_half_angle_deg: Degrees,
    /// Height of its eyes and ears above the entity's origin
    #[field(default = 1.6)]
    pub eye_height_m: f32,
    /// How much of a noise gets through each collider in the way
    #[field(default = 0.5, range(0.0, 1.0))]
    pub wall_pass_fraction: f32,
    /// The quietest noise it notices, as a fraction of the noise's loudness at its source
    #[field(default = 0.1, range(0.0, 1.0))]
    pub hearing_threshold_fraction: f32,
}

/// Lets Perception entities see the entity
#[derive(Clone, Debug, Reflect, Component)]
pub struct Perceivable {
    /// Height above the entity's origin of its middle, which no wall may hide; it is taken to be twice as tall
    #[field(default = 1.0)]
    pub center_height_m: f32,
}

/// What the entity saw and heard this tick (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = AiKey, runtime_of = Perception)]
pub struct PerceptionRuntime {
    pub seen: Option<EntityRef>,
    // Stays where it saw something last.
    pub seen_position: WorldPosition,
    pub heard_level_fraction: f32,
    pub heard_source: Option<EntityRef>,
    pub heard_position: WorldPosition,
}

/// A noise NPCs with Perception may hear
#[derive(Clone, Debug, Reflect)]
pub struct NoiseRequest {
    /// What made it; may be empty
    pub source: Option<EntityRef>,
    /// Where it was
    pub position: WorldPosition,
    /// How far away it can be heard
    #[field(default = 10.0, at_least = 0.0)]
    pub range_m: f32,
}
impl Request for NoiseRequest {}

#[derive(Clone, Copy)]
struct SightTarget {
    entity: EntityId,
    center: WorldPosition,
    origin: WorldPosition,
}

/// What can be seen, sorted along the axis on which it is spread wider, so that each observer looks at few of them.
struct SightTargets {
    sorted: Vec<SightTarget>,
    along: fn(&WorldPosition) -> f64,
}

impl SightTargets {
    fn new(mut targets: Vec<SightTarget>) -> Self {
        let extent = |along: fn(&WorldPosition) -> f64| {
            let places = targets.iter().map(|target| along(&target.center));
            let (low, high) = places.fold((f64::INFINITY, f64::NEG_INFINITY), |(low, high), at| {
                (low.min(at), high.max(at))
            });
            high - low
        };
        let along = if extent(|place| place.z) > extent(|place| place.x) {
            |place: &WorldPosition| place.z
        } else {
            |place: &WorldPosition| place.x
        };
        targets.sort_by(|a, b| along(&a.center).total_cmp(&along(&b.center)));
        Self {
            sorted: targets,
            along,
        }
    }

    fn near(&self, eye: &WorldPosition, range_m: f64) -> &[SightTarget] {
        let offset = |target: &SightTarget| (self.along)(&target.center) - (self.along)(eye);
        let first = self
            .sorted
            .partition_point(|target| offset(target) < -range_m);
        let near = &self.sorted[first..];
        &near[..near.partition_point(|target| offset(target) <= range_m)]
    }
}

fn raised(position: WorldPosition, height_m: f32) -> WorldPosition {
    position + DVec3::new(0.0, f64::from(height_m), 0.0)
}

pub(crate) fn perceive(
    entities: &Entities,
    physics: Physics,
    mut noises: Taker<NoiseRequest>,
    perceivables: Query<(EntityId, &Perceivable, &GlobalTransform)>,
    mut observers: Query<(
        EntityId,
        &Perception,
        &mut PerceptionRuntime,
        &GlobalTransform,
    )>,
) {
    let noises = noises.take();
    let targets = perceivables
        .iter()
        .map(|(entity, target, place)| SightTarget {
            entity,
            center: raised(place.position, target.center_height_m),
            origin: place.position,
        });
    let targets = SightTargets::new(targets.collect());
    for (entity, senses, perception, place) in &mut observers {
        let head = Head {
            entity,
            senses,
            position: raised(place.position, senses.eye_height_m),
            forward: place.forward(),
            physics: &physics,
        };
        let seen = head.find_seen(&targets);
        perception.seen = seen.and_then(|seen| entities.find_ref(seen.entity));
        if let Some(seen) = seen {
            perception.seen_position = seen.origin;
        }
        let loudest = head.find_loudest(&noises, entities);
        perception.heard_level_fraction = loudest.map_or(0.0, |(level, _)| level);
        perception.heard_source = loudest.and_then(|(_, noise)| noise.source);
        if let Some((_, noise)) = loudest {
            perception.heard_position = noise.position;
        }
    }
}

struct Head<'a> {
    entity: EntityId,
    senses: &'a Perception,
    position: WorldPosition,
    forward: Vec3,
    physics: &'a Physics<'a>,
}

impl Head<'_> {
    /// The nearest in the sight cone with no wall before it. Of two equally near, the one with the higher id.
    fn find_seen(&self, targets: &SightTargets) -> Option<SightTarget> {
        let range_m = f64::from(self.senses.sight_range_m);
        if range_m <= 0.0 {
            return None;
        }
        let cos_half_angle = self.senses.sight_half_angle_deg.0.to_radians().cos();
        let mut nearest_m = range_m;
        let mut nearest = None::<SightTarget>;
        for target in targets.near(&self.position, range_m) {
            let offset = target.center.offset_from(self.position);
            let distance_m = offset.length();
            let is_nearer = distance_m < nearest_m
                || (distance_m == nearest_m
                    && nearest.is_none_or(|nearest| target.entity > nearest.entity));
            if target.entity == self.entity || distance_m <= 0.0 || !is_nearer {
                continue;
            }
            if self.cos_off_forward(target) >= cos_half_angle && self.has_clear_view(target) {
                nearest_m = distance_m;
                nearest = Some(*target);
            }
        }
        nearest
    }

    /// How far aside the part of the target is that lies nearest to the middle of the view: up close, or with a low
    /// target, its center can be far below eyes that look right at it.
    fn cos_off_forward(&self, target: &SightTarget) -> f32 {
        let feet = target.origin.offset_from(self.position).as_vec3();
        let to_center = target.center.offset_from(target.origin).as_vec3();
        let head = feet + 2.0 * to_center;
        let cos_at = |height: f32| {
            let point = Vec3::new(feet.x, height, feet.z);
            point.normalize_or(self.forward).dot(self.forward)
        };
        let (low, high) = (feet.y.min(head.y), feet.y.max(head.y));
        let ahead = feet.x * self.forward.x + feet.z * self.forward.z;
        let beside_squared = feet.x * feet.x + feet.z * feet.z;
        let straight_on = if ahead > 0.0 {
            self.forward.y * beside_squared / ahead
        } else {
            low
        };
        [low, high, straight_on.clamp(low, high)]
            .into_iter()
            .map(cos_at)
            .fold(-1.0, f32::max)
    }

    fn has_clear_view(&self, target: &SightTarget) -> bool {
        let filter = PhysicsQueryFilter {
            layers: self.physics.world().wall_layers(),
            ignore: &[self.entity, target.entity],
            ..Default::default()
        };
        let ray = Raycast::between(self.position, target.center, 0.0, filter);
        self.physics.raycast_closest(&ray).is_none()
    }

    /// The loudest noise that it notices, and how loud that is here.
    fn find_loudest<'n>(
        &self,
        noises: &'n [NoiseRequest],
        entities: &Entities,
    ) -> Option<(f32, &'n NoiseRequest)> {
        let mut loudest = None;
        for noise in noises {
            let is_loudest = |level: f32| {
                level >= self.senses.hearing_threshold_fraction
                    && level > loudest.map_or(0.0, |(loudest, _)| loudest)
            };
            let range_m = f64::from(noise.range_m);
            let distance_m = noise.position.distance_to(self.position);
            if range_m <= 0.0 || distance_m >= range_m {
                continue;
            }
            let level_in_the_open = 1.0 - (distance_m / range_m) as f32;
            let source = entities.resolve(&noise.source);
            if source == Some(self.entity) || !is_loudest(level_in_the_open) {
                continue;
            }
            let walls = self.count_walls_to(noise.position, source);
            let level = level_in_the_open * self.senses.wall_pass_fraction.powi(walls as i32);
            if is_loudest(level) {
                loudest = Some((level, noise));
            }
        }
        loudest
    }

    fn count_walls_to(&self, noise: WorldPosition, source: Option<EntityId>) -> usize {
        let filter = PhysicsQueryFilter {
            layers: self.physics.world().wall_layers(),
            ignore: &[self.entity, source.unwrap_or(self.entity)],
            ..Default::default()
        };
        let ray = Raycast::between(noise, self.position, 0.0, filter);
        let mut walls: Vec<EntityId> = (self.physics.raycast_all(&ray).into_iter())
            // A noise made inside a wall is not behind it.
            .filter(|hit| hit.distance_m > 0.0)
            .map(|hit| hit.entity)
            .collect();
        walls.sort_unstable();
        walls.dedup();
        walls.len()
    }
}
