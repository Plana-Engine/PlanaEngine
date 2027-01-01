//! What a step reports about bodies that begin to touch.

use std::collections::BTreeSet;
use std::sync::{Mutex, PoisonError};

use plana_world::entity::EntityId;
use plana_world::world::Entities;
use rapier3d_f64::prelude::{
    Collider, ColliderHandle, ColliderSet, CollisionEvent, ContactPair, EventHandler, PhysicsWorld,
    Real, RigidBodySet, SoftBodySet, SoftBodyTearEvent, Vector,
};

use crate::components::CollisionMessage;
use crate::convert::position_of;
use crate::tag::Tag;

/// Rapier's threads report to it, in any order.
#[derive(Default)]
pub(crate) struct ContactCollector(Mutex<Vec<NewContact>>);

struct NewContact {
    entities: [EntityId; 2],
    colliders: [ColliderHandle; 2],
    message: CollisionMessage,
}

/// What begins to touch as one, however many parts it has.
#[derive(PartialEq, Eq, PartialOrd, Ord)]
enum Whole {
    Body((u32, u32)),
    /// What stands still has colliders without a body.
    Still(EntityId),
}

impl Whole {
    fn of(collider: &Collider) -> Self {
        collider.parent().map_or_else(
            || Self::Still(Tag::of(collider).entity),
            |body| Self::Body(body.into_raw_parts()),
        )
    }
}

fn whole_pair(rapier: &PhysicsWorld, colliders: [ColliderHandle; 2]) -> [Whole; 2] {
    let mut key = colliders.map(|collider| Whole::of(&rapier.colliders[collider]));
    key.sort_unstable();
    key
}

/// Whether other parts of the two touch since before this step.
fn touched_before(
    rapier: &PhysicsWorld,
    new_pairs: &BTreeSet<[(u32, u32); 2]>,
    colliders: [ColliderHandle; 2],
) -> bool {
    let bodies = colliders.map(|collider| rapier.colliders[collider].parent());
    let bodies = bodies.into_iter().flatten();
    let parts: Vec<_> = bodies.map(|body| rapier.bodies[body].colliders()).collect();
    // Two bodies of one part each have no other parts.
    if matches!(parts[..], [[_], [_]]) {
        return false;
    }
    // One of the two moves, and so has a body.
    let few = parts.into_iter().min_by_key(|parts| parts.len());
    let few = few.unwrap_or_default().iter();
    let wholes = whole_pair(rapier, colliders);
    few.flat_map(|part| rapier.narrow_phase.contact_pairs_with(*part))
        .filter(|pair| pair.has_any_active_contact())
        .map(|pair| [pair.collider1, pair.collider2])
        .any(|pair| !new_pairs.contains(&pair_key(pair)) && whole_pair(rapier, pair) == wholes)
}

fn pair_key(colliders: [ColliderHandle; 2]) -> [(u32, u32); 2] {
    let mut key = colliders.map(ColliderHandle::into_raw_parts);
    key.sort_unstable();
    key
}

impl ContactCollector {
    /// In an order that does not depend on the threads. Pieces of one thing that broke meet each other too.
    /// Two things of several parts begin to touch once, with the parts that meet first and hardest.
    pub fn into_messages(
        self,
        rapier: &PhysicsWorld,
        entities: &Entities,
    ) -> Vec<CollisionMessage> {
        let mut found = self.0.into_inner().unwrap_or_else(PoisonError::into_inner);
        let new_pairs = found.iter().map(|contact| pair_key(contact.colliders));
        let new_pairs = new_pairs.collect();
        found.retain(|contact| !touched_before(rapier, &new_pairs, contact.colliders));
        found.sort_by(|new, other_new| {
            let (contact, other) = (&new.message, &other_new.message);
            let harder_first = other
                .normal_impulse_ns
                .total_cmp(&contact.normal_impulse_ns);
            let place = |contact: &CollisionMessage| {
                let point = contact.contact_point;
                [point.x, point.y, point.z].map(f64::to_bits)
            };
            (new.entities.cmp(&other_new.entities))
                .then(harder_first)
                .then_with(|| place(contact).cmp(&place(other)))
        });
        let mut met = BTreeSet::new();
        found.retain(|contact| met.insert(whole_pair(rapier, contact.colliders)));
        (found.into_iter())
            .map(|contact| CollisionMessage {
                entity_a: entities.make_ref(contact.entities[0]),
                entity_b: entities.make_ref(contact.entities[1]),
                ..contact.message
            })
            .collect()
    }
}

impl EventHandler for ContactCollector {
    fn handle_collision_event(
        &self,
        bodies: &RigidBodySet,
        colliders: &ColliderSet,
        event: CollisionEvent,
        pair: Option<&ContactPair>,
    ) {
        let (CollisionEvent::Started(..), Some(pair)) = (event, pair) else {
            return;
        };
        let Some((manifold, point)) = pair.find_deepest_contact() else {
            return;
        };
        let [first, second] = [pair.collider1, pair.collider2].map(|collider| &colliders[collider]);
        let normal = manifold.data.normal;
        let place = first.position().transform_point(point.local_p1);
        let body = |collider: &Collider| collider.parent().and_then(|body| bodies.get(body));
        let velocity =
            |collider| body(collider).map_or(Vector::ZERO, |body| body.velocity_at_point(place));
        let inverse_mass = |collider| match body(collider) {
            Some(body) if body.is_dynamic() && body.mass() > 0.0 => 1.0 / body.mass(),
            _ => 0.0,
        };
        let relative = velocity(first) - velocity(second);
        let closing_speed = relative.dot(normal).max(0.0);
        let inverse_mass: Real = inverse_mass(first) + inverse_mass(second);
        let impulse = if inverse_mass > 0.0 {
            closing_speed / inverse_mass
        } else {
            0.0
        };
        let (mut a, mut b, mut normal) = (Tag::of(first), Tag::of(second), normal);
        if b.entity < a.entity {
            (a, b, normal) = (b, a, -normal);
        }
        let message = CollisionMessage {
            contact_point: position_of(place),
            a_to_b_normal: normal.as_vec3(),
            normal_impulse_ns: impulse as f32,
            relative_speed_mps: relative.length() as f32,
            surface_a: a.surface,
            surface_b: b.surface,
            ..CollisionMessage::default()
        };
        let mut found = self.0.lock().unwrap_or_else(PoisonError::into_inner);
        found.push(NewContact {
            entities: [a.entity, b.entity],
            colliders: [pair.collider1, pair.collider2],
            message,
        });
    }

    fn handle_contact_force_event(
        &self,
        _: Real,
        _: &RigidBodySet,
        _: &ColliderSet,
        _: &ContactPair,
        _: Real,
    ) {
    }

    fn handle_soft_body_tear_event(&self, _: &SoftBodySet, _: &SoftBodyTearEvent) {}
}
