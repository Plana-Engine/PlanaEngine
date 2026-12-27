//! What a step reports about bodies that begin to touch.

use std::sync::{Mutex, PoisonError};

use plana_world::entity::{EntityId, EntityRef};
use plana_world::world::Entities;
use rapier3d_f64::prelude::{
    ColliderSet, CollisionEvent, ContactPair, EventHandler, Real, RigidBodySet, SoftBodySet,
    SoftBodyTearEvent, Vector,
};

use crate::components::CollisionMessage;
use crate::convert::{position_of, vec3_of};
use crate::tag::Tag;

/// Rapier's threads report to it, in any order.
#[derive(Default)]
pub(crate) struct ContactCollector(Mutex<Vec<(EntityId, EntityId, CollisionMessage)>>);

impl ContactCollector {
    /// In an order that does not depend on the threads.
    pub fn into_messages(self, entities: &Entities) -> Vec<CollisionMessage> {
        let mut found = self.0.into_inner().unwrap_or_else(PoisonError::into_inner);
        found.sort_by(|(a, b, contact), (other_a, other_b, other)| {
            let harder_first = other
                .normal_impulse_ns
                .total_cmp(&contact.normal_impulse_ns);
            let place = |contact: &CollisionMessage| {
                let point = contact.contact_point;
                [point.x, point.y, point.z].map(f64::to_bits)
            };
            (a, b)
                .cmp(&(other_a, other_b))
                .then(harder_first)
                .then_with(|| place(contact).cmp(&place(other)))
        });
        let reference = |entity: EntityId| {
            if entities.is_alive(entity) {
                entities.make_ref(entity)
            } else {
                EntityRef::default()
            }
        };
        (found.into_iter())
            .map(|(a, b, contact)| CollisionMessage {
                entity_a: reference(a),
                entity_b: reference(b),
                ..contact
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
        let body = |collider: &rapier3d_f64::prelude::Collider| {
            collider.parent().and_then(|body| bodies.get(body))
        };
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
        let contact = CollisionMessage {
            contact_point: position_of(place),
            a_to_b_normal: vec3_of(normal),
            normal_impulse_ns: impulse as f32,
            relative_speed_mps: relative.length() as f32,
            surface_a: a.surface,
            surface_b: b.surface,
            ..CollisionMessage::default()
        };
        let mut found = self.0.lock().unwrap_or_else(PoisonError::into_inner);
        found.push((a.entity, b.entity, contact));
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
