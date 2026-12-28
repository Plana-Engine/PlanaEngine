//! What moves by itself or is pushed around, for what gives way to it: water, snow, mud and reeds.

use plana_core::math::{Vec3, WorldPosition};
use plana_world::SystemParam;
use plana_world::components::GlobalTransform;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::params::Srv;

use crate::character::{CharacterMovement, CharacterMovementRuntime};
use crate::components::{BodyMotionKind, RigidBody};
use crate::physics_world::{BodyBounds, PhysicsWorld};
use crate::ragdoll::RagdollRuntime;

type Walker = (
    EntityId,
    &'static CharacterMovement,
    &'static CharacterMovementRuntime,
    &'static GlobalTransform,
);

#[derive(SystemParam)]
pub struct Movers<'w> {
    physics: Srv<'w, PhysicsWorld>,
    bodies: Query<'w, (EntityId, &'static RigidBody)>,
    ragdolls: Query<'w, (EntityId, &'static RagdollRuntime)>,
    characters: Query<'w, Walker>,
}

/// A body, a limb of a ragdoll or a character on its feet.
#[derive(Clone, Copy, Debug)]
pub struct MovingBody {
    pub entity: EntityId,
    /// Counts the limbs of a ragdoll, hips first.
    pub part: u32,
    pub is_walker: bool,
    pub center: WorldPosition,
    pub velocity_mps: Vec3,
    pub half_width_m: f32,
    pub half_height_m: f32,
}

impl Movers<'_> {
    pub fn find(&self) -> Vec<MovingBody> {
        let bodies = self.bodies.iter();
        let bodies = bodies.filter(|(_, body)| body.motion_kind != BodyMotionKind::Static);
        let ragdolls = self.ragdolls.iter();
        let ragdolls = ragdolls.filter(|(_, ragdoll)| ragdoll.is_physics_active());
        let parts = (bodies.map(|(entity, _)| entity))
            .chain(ragdolls.map(|(entity, _)| entity))
            .flat_map(|entity| {
                let parts = (0..).zip(self.physics.body_bounds(entity));
                parts.map(move |(part, bounds)| MovingBody::of_part(entity, part, &bounds))
            });
        let is_ragdoll = |entity: EntityId| {
            let ragdoll = self.ragdolls.get(entity);
            ragdoll.is_some_and(|(_, ragdoll)| ragdoll.is_physics_active())
        };
        let characters = (self.characters.iter())
            .filter(|&(entity, ..)| !is_ragdoll(entity))
            .map(MovingBody::of_character);
        parts.chain(characters).collect()
    }
}

impl MovingBody {
    fn of_part(entity: EntityId, part: u32, bounds: &BodyBounds) -> Self {
        Self {
            entity,
            part,
            is_walker: false,
            center: bounds.center,
            velocity_mps: bounds.linear_velocity_mps,
            half_width_m: f32::midpoint(bounds.half_extents_m.x, bounds.half_extents_m.z),
            half_height_m: bounds.half_extents_m.y,
        }
    }

    fn of_character(
        (entity, character, motion, feet): (
            EntityId,
            &CharacterMovement,
            &CharacterMovementRuntime,
            &GlobalTransform,
        ),
    ) -> Self {
        let cylinder_half_height_m = if motion.using_crouch_shape {
            character.crouch_cylinder_half_height_m
        } else {
            character.standing_cylinder_half_height_m
        };
        let half_height_m = character.capsule_radius_m + cylinder_half_height_m;
        Self {
            entity,
            part: 0,
            is_walker: true,
            center: feet.position.translated(Vec3::Y * half_height_m),
            velocity_mps: motion.velocity_mps,
            // Legs are thinner than the capsule around them.
            half_width_m: 0.5 * character.capsule_radius_m,
            half_height_m,
        }
    }

    pub fn is_main_part(&self) -> bool {
        self.part == 0
    }
    pub fn bottom(&self) -> WorldPosition {
        self.center.translated(Vec3::NEG_Y * self.half_height_m)
    }
}
