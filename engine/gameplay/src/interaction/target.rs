use plana_core::math::WorldPosition;
use plana_physics::components::Collider;
use plana_physics::queries::{Physics, PhysicsQueryFilter, Raycast};
use plana_world::SystemParam;
use plana_world::components::GlobalTransform;
use plana_world::entity::EntityId;
use plana_world::query::Query;

use super::{Interactable, Interactor};

/// The character or NPC that uses a target.
#[derive(Clone, Copy)]
pub(super) struct Actor<'a> {
    pub entity: EntityId,
    pub settings: &'a Interactor,
    pub place: &'a GlobalTransform,
}

#[derive(SystemParam)]
pub(super) struct Targets<'w> {
    pub physics: Physics<'w>,
    pub interactables: Query<'w, (EntityId, &'static Interactable)>,
    places: Query<'w, &'static GlobalTransform>,
    colliders: Query<'w, &'static Collider>,
}

impl<'w> Targets<'w> {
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
            physics: &self.physics,
        })
    }
}

pub(super) struct Target<'a, 'w> {
    pub entity: EntityId,
    pub settings: &'a Interactable,
    place: &'a GlobalTransform,
    collider: Option<&'a Collider>,
    physics: &'a Physics<'w>,
}

impl Target<'_, '_> {
    pub fn center(&self) -> WorldPosition {
        self.collider.map_or(self.place.position, |collider| {
            self.place.transform_point3(collider.local_offset_m)
        })
    }

    /// On its physics body; its position stands for the whole target while it has none.
    fn closest_point_to(&self, from: WorldPosition) -> WorldPosition {
        self.physics
            .find_closest_point(self.entity, from)
            .unwrap_or(self.place.position)
    }

    pub fn reach_m(&self, actor: &Actor) -> f64 {
        f64::from(actor.settings.reach_m.min(self.settings.max_distance_m))
    }

    pub fn distance_m(&self, actor: &Actor) -> f64 {
        let from = actor.place.position;
        self.closest_point_to(from).distance_to(from)
    }

    pub fn is_seen_by(&self, actor: &Actor) -> bool {
        const CLEARANCE_M: f64 = 1.0e-3;
        let eye = actor.place.transform_point3(actor.settings.probe_offset_m);
        let filter = PhysicsQueryFilter {
            ignore: &[actor.entity, self.entity],
            ..PhysicsQueryFilter::default()
        };
        [self.closest_point_to(eye), self.center()]
            .into_iter()
            .any(|point| {
                let ray = Raycast::between(eye, point, CLEARANCE_M, filter);
                self.physics.raycast_closest(&ray).is_none()
            })
    }
}
