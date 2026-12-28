use plana_core::math::{Vec3, WorldPosition};
use plana_physics::components::Collider;
use plana_physics::queries::{Physics, PhysicsQueryFilter, Raycast};
use plana_world::SystemParam;
use plana_world::components::{ChildOf, GlobalTransform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::{Entities, MAX_PARENT_DEPTH};

use super::{Interactable, Interactor};

/// The character or NPC that uses a target.
#[derive(Clone, Copy)]
pub(super) struct Actor<'a> {
    pub entity: EntityId,
    pub settings: &'a Interactor,
    pub place: &'a GlobalTransform,
}

impl Actor<'_> {
    fn eye(&self) -> WorldPosition {
        self.place.transform_point3(self.settings.probe_offset_m)
    }

    /// The point of the body, from its origin to its eye, that is closest to `to`: a thing at the height of the chest is
    /// as near as one at the feet.
    fn closest_point_to(&self, to: WorldPosition) -> WorldPosition {
        let feet = self.place.position;
        let up = self.eye().offset_from(feet);
        let length_squared = up.length_squared();
        if length_squared <= f64::EPSILON {
            return feet;
        }
        let along = to.offset_from(feet).dot(up) / length_squared;
        feet + up * along.clamp(0.0, 1.0)
    }

    pub fn distance_to(&self, point: WorldPosition) -> f64 {
        self.closest_point_to(point).distance_to(point)
    }
}

#[derive(SystemParam)]
pub(super) struct Targets<'w> {
    entities: &'w Entities,
    pub physics: Physics<'w>,
    pub interactables: Query<'w, (EntityId, &'static Interactable)>,
    places: Query<'w, &'static GlobalTransform>,
    colliders: Query<'w, &'static Collider>,
    parents: Query<'w, &'static ChildOf>,
}

impl<'w> Targets<'w> {
    /// Whether the entity is `whole` or hangs under it. Only the root has a collider: the seats of a car do not.
    pub fn is_part_of(&self, entity: EntityId, whole: EntityId) -> bool {
        let parent_of = |&entity: &EntityId| {
            let child_of = self.parents.get(entity)?;
            self.entities.resolve(&child_of.parent)
        };
        std::iter::successors(Some(entity), parent_of)
            .take(MAX_PARENT_DEPTH as usize + 1)
            .any(|entity| entity == whole)
    }

    pub fn find_enabled(&self, entity: EntityId) -> Option<Target<'_, 'w>> {
        let (_, settings) = self.interactables.find(entity)?;
        Some(Target {
            entity,
            settings: Some(settings).filter(|settings| settings.enabled)?,
            place: self.places.find(entity)?,
            collider: self
                .colliders
                .find(entity)
                .filter(|collider| collider.enabled),
            targets: self,
        })
    }
}

pub(super) struct Target<'a, 'w> {
    pub entity: EntityId,
    pub settings: &'a Interactable,
    place: &'a GlobalTransform,
    collider: Option<&'a Collider>,
    targets: &'a Targets<'w>,
}

impl Target<'_, '_> {
    pub fn center(&self) -> WorldPosition {
        self.collider.map_or(self.place.position, |collider| {
            self.place.transform_point3(collider.local_offset_m)
        })
    }

    /// On its physics body; its position stands for the whole target while it has none.
    fn closest_point_to(&self, from: WorldPosition) -> WorldPosition {
        self.targets
            .physics
            .find_closest_point(self.entity, from)
            .unwrap_or(self.place.position)
    }

    pub fn reach_m(&self, actor: &Actor) -> f64 {
        f64::from(actor.settings.reach_m.min(self.settings.max_distance_m))
    }

    pub fn distance_m(&self, actor: &Actor) -> f64 {
        let nearest = self.closest_point_to(actor.closest_point_to(self.center()));
        actor.distance_to(self.closest_point_to(actor.closest_point_to(nearest)))
    }

    pub fn is_seen_by(&self, actor: &Actor) -> bool {
        const CLEARANCE_M: f64 = 1.0e-3;
        let eye = actor.eye();
        let filter = PhysicsQueryFilter {
            ignore: &[actor.entity],
            ..PhysicsQueryFilter::default()
        };
        [self.closest_point_to(eye), self.center()]
            .into_iter()
            .any(|point| {
                let ray = Raycast::between(eye, point, CLEARANCE_M, filter);
                let hit = self.targets.physics.raycast_closest(&ray);
                hit.is_none_or(|hit| self.targets.is_part_of(self.entity, hit.entity))
            })
    }

    pub fn direction_from(&self, actor: &Actor) -> Vec3 {
        self.center().offset_from(actor.place.position).as_vec3()
    }
}
