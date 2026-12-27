//! What tools show of physics.

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;
use plana_core::reflect::NamedEnum;
use plana_world::components::Name;
use plana_world::entity::EntityId;
use plana_world::world::World;

use crate::character::CharacterControllerRuntime;
use crate::convert::vec3_of;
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
            let shown = world.get::<CharacterControllerRuntime>(entity);
            let shown = shown.cloned().unwrap_or_default();
            json_object! {
                "EntityIndex": entity.index,
                "State": shown.state.name(),
                "Grounded": shown.is_grounded,
            }
        });
        let ragdolls = simulation.ragdolls.keys().map(|&entity| {
            let shown = world.get::<RagdollRuntime>(entity);
            let shown = shown.cloned().unwrap_or_default();
            json_object! {
                "EntityIndex": entity.index,
                "State": shown.state.name(),
                "ActiveTimerSec": shown.active_elapsed_sec,
                "SettledTimerSec": shown.settled_elapsed_sec,
            }
        });
        json_object! {
            "Gravity": numbers(Vec3::UP * GRAVITY_MPS2),
            "StepsExecuted": simulation.steps,
            "LastStepMs": self.last_step().as_secs_f64() * 1000.0,
            "TotalBodies": self.total_body_count(),
            "ActiveBodies": self.active_body_count(),
            "TrackedEntities": simulation.bodies.len(),
            "TrackedCharacters": simulation.characters.len(),
            "TrackedRagdolls": simulation.ragdolls.len(),
            "Characters": list(characters),
            "Ragdolls": list(ragdolls),
            "LastStepContacts": simulation.contacts.len(),
        }
    }

    pub fn inspect_entity(&self, world: &World, entity: EntityId) -> Json {
        let Some(uuid) = world.entities().uuid(entity) else {
            return json_object! {"Alive": false};
        };
        let simulation = &self.simulation;
        let mut shown = json_object! {
            "Uuid": uuid.to_string(),
            "Name": world.get::<Name>(entity).map_or("", |name| name.name.as_str()),
        };
        if let Some(body) = simulation.bodies.get(&entity) {
            let moved = &simulation.rapier.bodies[body.handle];
            let surface = Tag::of(&simulation.rapier.colliders[body.collider]).surface;
            let body = json_object! {
                "Active": self.is_body_active(entity),
                "Layer": body.wanted.layer.text(),
                "Surface": surface.name(),
                "LinearVelocity": numbers(vec3_of(moved.linvel())),
                "AngularVelocity": numbers(vec3_of(moved.angvel())),
            };
            shown.set("RigidBody", body);
        }
        let runtime = world.get::<CharacterControllerRuntime>(entity);
        if let (Some(character), Some(runtime)) = (simulation.characters.get(&entity), runtime) {
            let character = json_object! {
                "State": runtime.state.name(),
                "Grounded": runtime.is_grounded,
                "AppliedCrouchShape": character.is_crouching,
            };
            shown.set("Character", character);
        }
        let limbs = self.ragdoll_limb_poses(entity);
        if !limbs.is_empty() {
            let limbs = list(limbs.iter().map(inspect_limb));
            let ragdoll = json_object! {"ActivePhysics": true, "Limbs": limbs};
            shown.set("Ragdoll", ragdoll);
        } else if world.get::<Ragdoll>(entity).is_some() {
            let runtime = world.get::<RagdollRuntime>(entity);
            let runtime = runtime.cloned().unwrap_or_default();
            let ragdoll = json_object! {
                "ActivePhysics": false,
                "State": runtime.state.name(),
                "RecoveryTimerSec": runtime.recovery_elapsed_sec,
            };
            shown.set("Ragdoll", ragdoll);
        }
        shown
    }
}

fn inspect_limb(limb: &RagdollLimbPose) -> Json {
    let (at, turn) = (limb.position, limb.rotation);
    json_object! {
        "Bone": limb.bone.vrm_name(),
        "JointIndex": limb.joint.map_or(-1, i64::from),
        "WorldPosition": list([at.x, at.y, at.z].into_iter().map(Json::from)),
        "WorldRotation": list([turn.w, turn.x, turn.y, turn.z].into_iter().map(Json::from)),
    }
}
