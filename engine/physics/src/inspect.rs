//! What tools show of physics.

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;
use plana_core::reflect::NamedEnum;
use plana_world::components::Name;
use plana_world::entity::EntityId;
use plana_world::world::World;

use crate::character::CharacterMovementRuntime;
use crate::physics_world::{GRAVITY_MPS2, PhysicsWorld};
use crate::ragdoll::{Ragdoll, RagdollLimbPose, RagdollRuntime};
use crate::tag::Tag;

fn list(items: impl Iterator<Item = Json>) -> Json {
    items.collect::<Vec<_>>().into()
}

fn numbers(of: Vec3) -> Json {
    list([of.x, of.y, of.z].into_iter().map(Json::from))
}

impl PhysicsWorld {
    pub fn inspect(&self, world: &World) -> Json {
        let simulation = &self.simulation;
        let characters = simulation.characters.keys().map(|&entity| {
            let shown = world.get::<CharacterMovementRuntime>(entity);
            let shown = shown.cloned().unwrap_or_default();
            json_object! {
                "entity_index": entity.index,
                "state": shown.state.name(),
                "grounded": shown.is_grounded,
            }
        });
        let ragdolls = simulation.ragdolls.keys().map(|&entity| {
            let shown = world.get::<RagdollRuntime>(entity);
            let shown = shown.cloned().unwrap_or_default();
            json_object! {
                "entity_index": entity.index,
                "state": shown.state.name(),
                "active_timer_sec": shown.active_elapsed_sec,
                "settled_timer_sec": shown.settled_elapsed_sec,
            }
        });
        json_object! {
            "gravity": numbers(Vec3::Y * GRAVITY_MPS2),
            "steps_executed": simulation.steps,
            "last_step_ms": self.last_step().as_secs_f64() * 1000.0,
            "total_bodies": self.total_body_count(),
            "active_bodies": self.active_body_count(),
            "tracked_entities": simulation.bodies.len(),
            "tracked_characters": simulation.characters.len(),
            "tracked_ragdolls": simulation.ragdolls.len(),
            "broken_entities": simulation.breaking.broken.len(),
            "falling_parts": simulation.falling_count(),
            "characters": list(characters),
            "ragdolls": list(ragdolls),
            "last_step_contacts": simulation.contacts.len(),
        }
    }

    pub fn inspect_entity(&self, world: &World, entity: EntityId) -> Json {
        let Some(uuid) = world.entities().uuid(entity) else {
            return json_object! {"alive": false};
        };
        let simulation = &self.simulation;
        let mut shown = json_object! {
            "uuid": uuid.to_string(),
            "name": world.get::<Name>(entity).map_or("", |name| name.name.as_str()),
        };
        if let Some(body) = simulation.bodies.get(&entity) {
            let moved = body.handle.map(|handle| &simulation.rapier.bodies[handle]);
            let velocity = moved.map_or(Vec3::ZERO, |moved| moved.linvel().as_vec3());
            let spin = moved.map_or(Vec3::ZERO, |moved| moved.angvel().as_vec3());
            let surface = Tag::of(&simulation.rapier.colliders[body.collider]).surface;
            let body = json_object! {
                "active": self.is_body_active(entity),
                "layer": body.wanted.layer.text(),
                "surface": surface.name(),
                "linear_velocity": numbers(velocity),
                "angular_velocity": numbers(spin),
            };
            shown.set("RigidBody", body);
        }
        if let Some(broken) = simulation.breaking.broken.get(&entity) {
            let breakable = json_object! {
                "standing_pieces": broken.standing_count(),
                "falling_parts": broken.bodies().count(),
            };
            shown.set("Breakable", breakable);
        }
        let runtime = world.get::<CharacterMovementRuntime>(entity);
        if let (Some(character), Some(runtime)) = (simulation.characters.get(&entity), runtime) {
            let character = json_object! {
                "state": runtime.state.name(),
                "grounded": runtime.is_grounded,
                "applied_crouch_shape": character.is_crouching,
            };
            shown.set("character", character);
        }
        let limbs = self.ragdoll_limb_poses(entity);
        if !limbs.is_empty() {
            let limbs = list(limbs.iter().map(inspect_limb));
            let ragdoll = json_object! {"active_physics": true, "limbs": limbs};
            shown.set("Ragdoll", ragdoll);
        } else if world.get::<Ragdoll>(entity).is_some() {
            let runtime = world.get::<RagdollRuntime>(entity);
            let runtime = runtime.cloned().unwrap_or_default();
            let ragdoll = json_object! {
                "active_physics": false,
                "state": runtime.state.name(),
                "recovery_timer_sec": runtime.recovery_elapsed_sec,
            };
            shown.set("Ragdoll", ragdoll);
        }
        shown
    }
}

fn inspect_limb(limb: &RagdollLimbPose) -> Json {
    let (at, turn) = (limb.position, limb.rotation);
    json_object! {
        "bone": limb.bone.vrm_name(),
        "joint_index": limb.joint.map_or(-1, i64::from),
        "world_position": list([at.x, at.y, at.z].into_iter().map(Json::from)),
        "world_rotation": list([turn.w, turn.x, turn.y, turn.z].into_iter().map(Json::from)),
    }
}
