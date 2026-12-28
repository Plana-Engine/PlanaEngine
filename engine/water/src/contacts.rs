//! What touches a water surface, for the waves the renderer draws, and the splashes of what drops in.

use std::collections::VecDeque;

use plana_core::math::{Vec3, WorldPosition};
use plana_physics::character::{CharacterController, CharacterControllerRuntime};
use plana_physics::components::{BodyMotionKind, RigidBody};
use plana_physics::physics_world::{BodyBounds, PhysicsWorld};
use plana_physics::ragdoll::RagdollRuntime;
use plana_world::components::GlobalTransform;
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::commands::Commands;
use plana_world::world::params::{Res, ResMut, Srv};
use plana_world::{Resource, SystemParam};

use crate::WaterKey;
use crate::components::WaterSplash;
use crate::water_at::{WaterInfo, Waters};

/// A dynamic body or a character that reaches through the surface, taken as an ellipsoid.
#[derive(Clone, Copy, Debug)]
pub struct WaterContact {
    pub center: WorldPosition,
    /// Through the water, since the tick before.
    pub moved_m: Vec3,
    pub water_velocity_mps: Vec3,
    pub surface_y: f64,
    pub half_width_m: f32,
    pub half_height_m: f32,
}

#[derive(Clone, Debug, Default)]
pub struct WaterStep {
    pub tick: u64,
    pub delta_sec: f32,
    pub contacts: Vec<WaterContact>,
}

/// What touched water in the ticks that a picture may still have to show.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = WaterKey)]
pub struct WaterContacts {
    /// One per tick, oldest first.
    pub recent_steps: VecDeque<WaterStep>,
}

impl WaterContacts {
    /// A picture may be the first in so many ticks, and still shows the waves of all of them.
    pub const MAX_STEPS: usize = 600;
}

type Walker = (
    EntityId,
    &'static CharacterController,
    &'static CharacterControllerRuntime,
    &'static GlobalTransform,
);

/// What can touch water.
#[derive(SystemParam)]
pub(crate) struct Movers<'w> {
    physics: Srv<'w, PhysicsWorld>,
    bodies: Query<'w, (EntityId, &'static RigidBody)>,
    ragdolls: Query<'w, (EntityId, &'static RagdollRuntime)>,
    characters: Query<'w, Walker>,
}

struct MovingBody {
    center: WorldPosition,
    velocity_mps: Vec3,
    half_width_m: f32,
    half_height_m: f32,
    splashes: bool,
}

impl Movers<'_> {
    fn find(&self) -> Vec<MovingBody> {
        let bodies = self.bodies.iter();
        let bodies = bodies.filter(|(_, body)| body.motion_kind != BodyMotionKind::Static);
        let ragdolls = self.ragdolls.iter();
        let ragdolls = ragdolls.filter(|(_, ragdoll)| ragdoll.is_physics_active());
        let parts = (bodies.map(|(entity, _)| entity))
            .chain(ragdolls.map(|(entity, _)| entity))
            .flat_map(|entity| self.physics.body_bounds(entity).enumerate())
            .map(|(index, part)| MovingBody::of_part(&part, index == 0));
        let is_ragdoll = |entity: EntityId| {
            let ragdoll = self.ragdolls.get(entity);
            ragdoll.is_some_and(|(_, ragdoll)| ragdoll.is_physics_active())
        };
        let characters = (self.characters.iter())
            .filter(|&(entity, ..)| !is_ragdoll(entity))
            .map(|(_, character, motion, feet)| MovingBody::of_character(character, motion, feet));
        parts.chain(characters).collect()
    }
}

impl MovingBody {
    fn of_part(part: &BodyBounds, splashes: bool) -> Self {
        Self {
            center: part.center,
            velocity_mps: part.linear_velocity_mps,
            half_width_m: f32::midpoint(part.half_extents_m.x, part.half_extents_m.z),
            half_height_m: part.half_extents_m.y,
            splashes,
        }
    }

    fn of_character(
        character: &CharacterController,
        motion: &CharacterControllerRuntime,
        feet: &GlobalTransform,
    ) -> Self {
        let cylinder_half_height_m = if motion.using_crouch_shape {
            character.crouch_cylinder_half_height_m
        } else {
            character.standing_cylinder_half_height_m
        };
        let half_height_m = character.capsule_radius_m + cylinder_half_height_m;
        Self {
            center: feet.position.translated(Vec3::Y * half_height_m),
            velocity_mps: motion.velocity_mps,
            // Legs are thinner than the capsule around them.
            half_width_m: 0.5 * character.capsule_radius_m,
            half_height_m,
            splashes: true,
        }
    }

    fn reaches_through(&self, water: &WaterInfo) -> bool {
        let half_height_m = f64::from(self.half_height_m);
        self.center.y - half_height_m < water.surface.y
            && self.center.y + half_height_m > water.surface.y - f64::from(self.half_width_m)
    }

    /// Whether it was above the water a tick ago and drops fast enough.
    fn drops_in(&self, water: &WaterInfo, splash: &WaterSplash, delta_sec: f32) -> bool {
        let bottom_y = self.center.y - f64::from(self.half_height_m);
        let bottom_before_y = bottom_y - f64::from(self.velocity_mps.y * delta_sec);
        self.splashes
            && bottom_before_y >= water.surface.y
            && -self.velocity_mps.y >= splash.min_drop_speed_mps
    }
}

pub(crate) fn record_contacts(
    time: Res<FixedTime>,
    waters: Waters,
    movers: Movers,
    splashes: Query<&WaterSplash>,
    mut recorded: ResMut<WaterContacts>,
    commands: Commands,
) {
    // What drifts with the water leaves it smooth.
    const STILL_M: f32 = 0.0002;
    let mut contacts = Vec::new();
    for body in movers.find() {
        let Some(water) = waters.find(body.center) else {
            continue;
        };
        if !body.reaches_through(&water) {
            continue;
        }
        if let Some(splash) = splashes.get(water.water)
            && let Some(prefab) = &splash.prefab
            && body.drops_in(&water, splash, time.delta_sec)
        {
            commands.spawn_prefab(prefab, SpawnOptions::at(water.surface));
        }
        let moved_m = (body.velocity_mps - water.velocity_mps) * time.delta_sec;
        if moved_m.length() >= STILL_M {
            contacts.push(WaterContact {
                center: body.center,
                moved_m,
                water_velocity_mps: water.velocity_mps,
                surface_y: water.surface.y,
                half_width_m: body.half_width_m,
                half_height_m: body.half_height_m,
            });
        }
    }
    let steps = &mut recorded.recent_steps;
    if steps.len() == WaterContacts::MAX_STEPS {
        steps.pop_front();
    }
    steps.push_back(WaterStep {
        tick: time.tick,
        delta_sec: time.delta_sec,
        contacts,
    });
}
