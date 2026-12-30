//! What a step reports about bodies that begin to touch.

use std::collections::BTreeSet;
use std::sync::{Mutex, PoisonError};

use plana_world::entity::EntityId;
use plana_world::world::Entities;
use rapier3d_f64::prelude::{
    Collider, ColliderHandle, ColliderSet, CollisionEvent, ContactPair, EventHandler, PhysicsWorld,
    Real, RigidBodyHandle, RigidBodySet, SoftBodySet, SoftBodyTearEvent, Vector,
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

/// Whether other parts of the two bodies touch since before this step.
fn touched_before(
    rapier: &PhysicsWorld,
    new_pairs: &BTreeSet<[(u32, u32); 2]>,
    colliders: [ColliderHandle; 2],
) -> bool {
    let parts = |collider| -> &[ColliderHandle] {
        let body = rapier.colliders.get(collider).and_then(Collider::parent);
        let body = body.and_then(|body| rapier.bodies.get(body));
        body.map_or(&[], |body| body.colliders())
    };
    let [first, second] = colliders.map(parts);
    if first.len() < 2 && second.len() < 2 {
        return false;
    }
    let (few, many) = if first.len() < second.len() {
        (first, second)
    } else {
        (second, first)
    };
    let pairs = (few.iter()).flat_map(|part| rapier.narrow_phase.contact_pairs_with(*part));
    pairs
        .filter(|pair| many.contains(&pair.collider1) || many.contains(&pair.collider2))
        .any(|pair| {
            pair.has_any_active_contact()
                && !new_pairs.contains(&pair_key([pair.collider1, pair.collider2]))
        })
}

fn body_pair(rapier: &PhysicsWorld, colliders: [ColliderHandle; 2]) -> [Option<(u32, u32)>; 2] {
    let body = |collider| rapier.colliders.get(collider).and_then(Collider::parent);
    let mut key = colliders.map(|collider| body(collider).map(RigidBodyHandle::into_raw_parts));
    key.sort_unstable();
    key
}

fn pair_key(colliders: [ColliderHandle; 2]) -> [(u32, u32); 2] {
    let mut key = colliders.map(ColliderHandle::into_raw_parts);
    key.sort_unstable();
    key
}

impl ContactCollector {
    /// In an order that does not depend on the threads. Pieces of one thing that broke meet each other too.
    /// Two bodies of several parts begin to touch once, with the parts that meet first and hardest.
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
        found.retain(|contact| met.insert(body_pair(rapier, contact.colliders)));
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
