//! When ragdolls start, settle, get up and end.

use std::collections::BTreeSet;

use plana_core::math::{Quat, Vec2, Vec3, WorldPosition, yaw_rad_of_xz};
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::world::params::Steering;

use crate::bodies::Simulation;
use crate::character::{CharacterMovementRuntime, CharacterMovementState};
use crate::limbs::{ActiveRagdoll, RagdollMotion};
use crate::physics_world::PhysicsWorld;
use crate::queries::{Physics, PhysicsQueryFilter, Raycast};
use crate::ragdoll::{Ragdoll, RagdollLimbPose, RagdollRuntime, RagdollStart, RagdollState};
use crate::walker::Presence;

/// Where a lying body would stand.
#[derive(Clone, Copy, Debug)]
struct StandingSpot {
    position: WorldPosition,
    is_on_ground: bool,
}

/// What a ragdoll changes in the world.
pub(crate) struct RagdollBodies<'a, 'w> {
    pub transforms: &'a mut Query<'w, &'static mut Transform>,
    pub ragdolls: &'a mut Query<'w, &'static mut RagdollRuntime>,
    pub characters: &'a mut Query<'w, &'static mut CharacterMovementRuntime>,
    pub steering: &'a Steering<'w>,
}

impl PhysicsWorld {
    /// Lets a body fall from the pose it is in. One that falls already starts anew.
    pub fn start_ragdoll(&mut self, start: &RagdollStart) {
        self.simulation.add_ragdoll(start, &self.layers);
    }

    /// Empty unless the ragdoll is active.
    pub fn ragdoll_limb_poses(&self, entity: EntityId) -> &[RagdollLimbPose] {
        (self.simulation.ragdolls.get(&entity)).map_or(&[], |ragdoll| &ragdoll.poses)
    }

    /// What lies over the body, such as a table, does not count.
    fn spot_below_pelvis(&self, entities: &Entities, entity: EntityId) -> Option<StandingSpot> {
        const REACH_M: f64 = 1.25;
        let ragdoll = self.simulation.ragdolls.get(&entity)?;
        let pelvis = ragdoll.hips().position;
        let down = Raycast {
            origin: pelvis,
            max_distance_m: REACH_M,
            filter: PhysicsQueryFilter {
                layers: self.wall_layers(),
                ignore: &[entity],
                ..PhysicsQueryFilter::default()
            },
            ..Raycast::default()
        };
        let ground = Physics::new(entities, self).raycast_closest(&down);
        let fallback_m = ragdoll.component.fallback_ground_offset_m;
        Some(StandingSpot {
            position: ground.map_or(pelvis.translated(Vec3::Y * -fallback_m), |hit| hit.position),
            is_on_ground: ground.is_some(),
        })
    }

    pub(crate) fn recover_ragdolls(
        &mut self,
        entities_to_recover: BTreeSet<EntityId>,
        entities: &Entities,
        world: &mut RagdollBodies,
    ) {
        for entity in entities_to_recover {
            if world.steering.is_elsewhere(entity) {
                continue;
            }
            if let Some(spot) = self.spot_below_pelvis(entities, entity) {
                self.simulation.start_getting_up(entity, spot, world);
            }
        }
    }

    /// Moves the entities under their limbs, and lets those get up that lay still for long enough.
    pub(crate) fn follow_ragdolls(
        &mut self,
        entities: &Entities,
        components: &Query<&'static Ragdoll>,
        mut world: RagdollBodies,
        delta_sec: f32,
    ) {
        let active: Vec<EntityId> = (self.simulation.ragdolls.keys().copied())
            .filter(|entity| entities.is_alive(*entity))
            .collect();
        for entity in active {
            let Some(motion) = self.simulation.read_limbs(entity) else {
                continue;
            };
            let Some(spot) = self.spot_below_pelvis(entities, entity) else {
                continue;
            };
            if world.steering.is_elsewhere(entity) {
                let place = world.transforms.get(entity).map(|it| it.position);
                let walker = world.characters.get(entity);
                let velocity_mps = walker.map_or(Vec3::ZERO, |walker| walker.velocity_mps);
                if let Some(place) = place {
                    let away_m = place.offset_from(spot.position).as_vec3();
                    let pull = (away_m, velocity_mps - motion.pelvis_velocity_mps);
                    self.simulation.pull_ragdoll(entity, pull, delta_sec);
                    let radius_m = bounds_radius_m(&self.simulation.ragdolls[&entity], place);
                    if let Some(runtime) = world.ragdolls.get_mut(entity) {
                        runtime.current_bounds_radius_m = radius_m;
                    }
                }
                continue;
            }
            let ragdoll = &self.simulation.ragdolls[&entity];
            if let Some(mut transform) = world.transforms.get_mut(entity) {
                transform.edit(|transform| {
                    transform.position = spot.position;
                    if let Some(yaw_rad) = upright_yaw_rad(ragdoll) {
                        transform.rotation = Quat::from_axis_angle(Vec3::Y, yaw_rad);
                    }
                });
            }
            if let Some(character) = world.characters.get_mut(entity) {
                character.velocity_mps = motion.pelvis_velocity_mps;
                character.speed_over_ground_mps = 0.0;
                character.is_grounded = spot.is_on_ground;
            }
            let (Some(component), Some(runtime)) =
                (components.get(entity), world.ragdolls.get_mut(entity))
            else {
                continue;
            };
            runtime.state = RagdollState::ActivePhysics;
            runtime.max_limb_linear_speed_mps = motion.max_speed_mps;
            runtime.current_bounds_radius_m = bounds_radius_m(ragdoll, spot.position);
            let has_settled = settle(runtime, component, &motion, &spot, delta_sec);
            if has_settled && component.auto_recover_when_settled {
                self.simulation.start_getting_up(entity, spot, &mut world);
            }
        }
    }
}

/// Whether the ragdoll has lain still for as long as its component asks, or gets nowhere for so long that it never will:
/// a limb shakes in a wall, or it floats in deep water.
fn settle(
    runtime: &mut RagdollRuntime,
    component: &Ragdoll,
    motion: &RagdollMotion,
    spot: &StandingSpot,
    delta_sec: f32,
) -> bool {
    const LONGEST_SEC: f32 = 15.0;
    /// Faster it still falls or tumbles down a slope.
    const STUCK_SPEED_MPS: f32 = 1.0;
    runtime.active_elapsed_sec += delta_sec;
    let is_still = motion.is_asleep || motion.mass_speed_mps <= component.settle_speed_mps;
    if is_still && spot.is_on_ground {
        runtime.settled_elapsed_sec += delta_sec;
    } else {
        runtime.settled_elapsed_sec = 0.0;
    }
    let is_stuck =
        runtime.active_elapsed_sec >= LONGEST_SEC && motion.mass_speed_mps <= STUCK_SPEED_MPS;
    runtime.active_elapsed_sec >= component.min_active_duration_sec
        && (is_stuck || runtime.settled_elapsed_sec >= component.settle_required_duration_sec)
}

fn bounds_radius_m(ragdoll: &ActiveRagdoll, center: WorldPosition) -> f32 {
    const MIN_LIMB_REACH_M: f64 = 1.2;
    const LIMB_EXTENT_PADDING_M: f32 = 0.45;
    let reaches = ragdoll.poses.iter().map(|limb| limb.position);
    let reach_m = reaches.fold(MIN_LIMB_REACH_M, |reach, limb| {
        reach.max(limb.distance_to(center))
    });
    reach_m as f32 + LIMB_EXTENT_PADDING_M
}

/// The way the body faces once it stands: away from the head when it lies on its face.
fn upright_yaw_rad(ragdoll: &ActiveRagdoll) -> Option<f32> {
    let forward = ragdoll.pelvis_forward();
    let spine = ragdoll.spine();
    let mut facing = Vec2::new(spine.x, spine.z);
    if forward.y >= 0.0 {
        facing = -facing;
    }
    if facing.length() <= 0.01 {
        facing = Vec2::new(forward.x, forward.z);
    }
    (facing.length() > 1e-3).then(|| yaw_rad_of_xz(facing))
}

impl Simulation {
    /// Shows in the world which ragdolls started since the last tick.
    pub(crate) fn announce_ragdolls(&mut self, world: &mut RagdollBodies) {
        for (entity, velocity_mps) in std::mem::take(&mut self.started_ragdolls) {
            if let Some(runtime) = world.ragdolls.get_mut(entity) {
                *runtime = RagdollRuntime {
                    state: RagdollState::ActivePhysics,
                    max_limb_linear_speed_mps: velocity_mps.length(),
                    current_bounds_radius_m: runtime.current_bounds_radius_m,
                    ..RagdollRuntime::default()
                };
            }
            if let Some(character) = world.characters.get_mut(entity) {
                character.state = CharacterMovementState::Ragdoll;
                character.is_grounded = false;
                character.velocity_mps = velocity_mps;
            }
        }
    }

    /// Ends the ragdolls whose component is gone or off, and counts the time of those that get up.
    pub(crate) fn sync_ragdolls(
        &mut self,
        entities: &Entities,
        components: &Query<(EntityId, &'static Ragdoll)>,
        world: &mut RagdollBodies,
        delta_sec: f32,
    ) {
        let is_wanted = |entity: EntityId| {
            let component = components.get(entity);
            entities.is_alive(entity) && component.is_some_and(|(_, ragdoll)| ragdoll.enabled)
        };
        let stale: Vec<EntityId> = (self.ragdolls.keys().copied())
            .filter(|entity| !is_wanted(*entity))
            .collect();
        for entity in stale {
            self.remove_ragdoll(entity);
            self.return_to_character(entity, world);
        }
        for (entity, component) in components {
            self.update_ragdoll(entity, component);
            if world.steering.is_elsewhere(entity) {
                let runtime = world.ragdolls.get(entity);
                if !runtime.is_some_and(RagdollRuntime::is_physics_active) {
                    self.remove_ragdoll(entity);
                }
                continue;
            }
            let Some(runtime) = world.ragdolls.get_mut(entity) else {
                continue;
            };
            if !component.enabled {
                if runtime.state != RagdollState::Inactive {
                    *runtime = RagdollRuntime::default();
                }
            } else if runtime.is_physics_active() && !self.ragdolls.contains_key(&entity) {
                // The runtime outlives the limbs across a Fast Restart; without them a ragdoll cannot settle.
                self.return_to_character(entity, world);
            } else if runtime.is_recovering() && delta_sec > 0.0 {
                runtime.recovery_elapsed_sec += delta_sec;
                if runtime.recovery_elapsed_sec >= component.get_up_duration_sec {
                    *runtime = RagdollRuntime::default();
                }
            }
        }
    }

    fn start_getting_up(
        &mut self,
        entity: EntityId,
        spot: StandingSpot,
        world: &mut RagdollBodies,
    ) {
        let Some(ragdoll) = self.ragdolls.get(&entity) else {
            return;
        };
        let state = if ragdoll.pelvis_forward().y < 0.0 {
            RagdollState::GettingUpFaceDown
        } else {
            RagdollState::GettingUpFaceUp
        };
        let yaw_rad = upright_yaw_rad(ragdoll).unwrap_or(0.0);
        let rotation = Quat::from_axis_angle(Vec3::Y, yaw_rad);
        self.remove_ragdoll(entity);
        if let Some(mut transform) = world.transforms.get_mut(entity) {
            transform.edit(|transform| {
                transform.position = spot.position;
                transform.rotation = rotation;
            });
        }
        if let Some(runtime) = world.ragdolls.get_mut(entity) {
            *runtime = RagdollRuntime {
                state,
                active_elapsed_sec: runtime.active_elapsed_sec,
                ..RagdollRuntime::default()
            };
        }
        if let Some(character) = world.characters.get_mut(entity) {
            stand(character, CharacterMovementState::RecoveringFromRagdoll);
            self.stand_character(entity, spot.position, rotation);
        }
    }

    fn return_to_character(&mut self, entity: EntityId, world: &mut RagdollBodies) {
        if let Some(runtime) = world.ragdolls.get_mut(entity) {
            *runtime = RagdollRuntime::default();
        }
        let Some(character) = world.characters.get_mut(entity) else {
            return;
        };
        use CharacterMovementState::{Grounded, Ragdoll, RecoveringFromRagdoll};
        if !matches!(character.state, Ragdoll | RecoveringFromRagdoll) {
            return;
        }
        stand(character, Grounded);
        if let Some(transform) = world.transforms.get(entity) {
            self.stand_character(entity, transform.position, transform.rotation);
        }
    }

    fn stand_character(&mut self, entity: EntityId, position: WorldPosition, rotation: Quat) {
        self.teleport_character(entity, position, rotation);
        self.edit_character(entity, |character| character.presence = Presence::Walks);
    }
}

fn stand(character: &mut CharacterMovementRuntime, state: CharacterMovementState) {
    character.state = state;
    character.velocity_mps = Vec3::ZERO;
    character.speed_over_ground_mps = 0.0;
}
