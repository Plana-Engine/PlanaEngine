//! What a tick does with characters: input, jumps, launches and root motion become a velocity, the velocity a move.

use std::collections::{BTreeMap, BTreeSet};
use std::f32::consts::PI;

use plana_core::ground_motion::{GroundMoveLimits, facing_turn_step_rad, step_ground_velocity};
use plana_core::math::{
    Quat, Vec2, Vec3, safe_normalize_quat, yaw_forward, yaw_forward_xz, yaw_rad_of,
};
use plana_world::SystemParam;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::world::params::{Res, Steering, Taker};
use rapier3d_f64::prelude::Vector;

use crate::bodies::Simulation;
use crate::character::{
    CharacterController, CharacterControllerRuntime, CharacterExternalControl, CharacterMoveInput,
    CharacterMovementState, ground_move_limits_of,
};
use crate::components::PhysicsKey;
use crate::convert::{vec3_of, vector};
use crate::layers::Layers;
use crate::physics_world::{GRAVITY_MPS2, PhysicsWorld};
use crate::ragdoll::RagdollRuntime;
use crate::requests::{
    CharacterAnimationTurnRequest, CharacterJumpRequest, CharacterLaunchRequest,
    CharacterRootMotionRequest,
};
use crate::surface::{SurfaceMaterialsParams, SurfaceType};
use crate::systems::warn_if_moved_by_others;
use crate::walker::Slide;

#[derive(SystemParam)]
#[system_param(key = PhysicsKey)]
pub(crate) struct Characters<'w> {
    steering: Steering<'w>,
    surfaces: Res<'w, SurfaceMaterialsParams>,
    controllers: Query<'w, &'static CharacterController>,
    inputs: Query<'w, &'static CharacterMoveInput>,
    held: Query<'w, &'static CharacterExternalControl>,
    ragdolls: Query<'w, &'static RagdollRuntime>,
    transforms: Query<'w, &'static Transform>,
    runtimes: Query<'w, &'static mut CharacterControllerRuntime>,
    requests: CharacterRequests<'w>,
}

#[derive(SystemParam)]
#[system_param(key = PhysicsKey)]
struct CharacterRequests<'w> {
    jumps: Taker<'w, CharacterJumpRequest>,
    launches: Taker<'w, CharacterLaunchRequest>,
    root_motions: Taker<'w, CharacterRootMotionRequest>,
    turns: Taker<'w, CharacterAnimationTurnRequest>,
}

#[derive(Default)]
struct Asked {
    jumps: BTreeSet<EntityId>,
    launches: BTreeMap<EntityId, CharacterLaunchRequest>,
    /// The way and the turn.
    root_motions: BTreeMap<EntityId, (Vec3, f32)>,
    turns_rad: BTreeMap<EntityId, f32>,
}

impl CharacterRequests<'_> {
    fn take(&mut self, entities: &Entities) -> Asked {
        let mut asked = Asked::default();
        for jump in self.jumps.take() {
            asked.jumps.extend(entities.resolve(&jump.target));
        }
        for launch in self.launches.take() {
            if let Some(entity) = entities.resolve(&launch.target) {
                asked.launches.insert(entity, launch);
            }
        }
        for motion in self.root_motions.take() {
            if let Some(entity) = entities.resolve(&motion.target) {
                let (way, turn_rad) = asked.root_motions.entry(entity).or_default();
                *way += motion.world_delta_m;
                *turn_rad += motion.yaw_delta_rad;
            }
        }
        for turn in self.turns.take() {
            if let Some(entity) = entities.resolve(&turn.target) {
                *asked.turns_rad.entry(entity).or_default() += turn.yaw_delta_rad;
            }
        }
        asked
    }
}

/// A ragdoll or another system can move the entity instead; the character then has no collision of its own.
pub(crate) fn controller_moves(is_held: bool, runtime: &CharacterControllerRuntime) -> bool {
    use CharacterMovementState::{ExternalControl, Ragdoll};
    !is_held && !matches!(runtime.state, ExternalControl | Ragdoll)
}

/// What holds a character up.
#[derive(Clone, Copy)]
struct Support {
    surface: SurfaceType,
    /// Not on the way down to the next stair.
    is_touching: bool,
}

/// One character in one tick.
struct Mover<'a> {
    simulation: &'a mut Simulation,
    layers: &'a Layers,
    surfaces: &'a SurfaceMaterialsParams,
    entity: EntityId,
    controller: CharacterController,
    delta_sec: f32,
}

impl PhysicsWorld {
    /// Comes after the step of the bodies: before it, a lift on its way down still stands where the character has to go.
    pub(crate) fn step_characters(
        &mut self,
        entities: &Entities,
        mut world: Characters,
        delta_sec: f32,
    ) {
        let asked = world.requests.take(entities);
        let every: Vec<EntityId> = self.simulation.characters.keys().copied().collect();
        for entity in every {
            let Some(runtime) = world.runtimes.get_mut(entity) else {
                continue;
            };
            let ragdoll = world.ragdolls.get(entity);
            // The ragdoll decides how long getting up takes; without one the character stands on its own again.
            let gets_up = ragdoll.is_some_and(RagdollRuntime::is_recovering);
            if runtime.state == CharacterMovementState::RecoveringFromRagdoll && !gets_up {
                runtime.state = CharacterMovementState::Grounded;
            }
            let Some(controller) = world.controllers.get(entity).filter(|it| it.enabled) else {
                continue;
            };
            let Some(transform) = world.transforms.get(entity) else {
                continue;
            };
            let is_held = world.held.contains(entity);
            let mut mover = Mover {
                simulation: &mut self.simulation,
                layers: &self.layers,
                surfaces: &world.surfaces,
                entity,
                controller: controller.clone(),
                delta_sec,
            };
            if world.steering.is_elsewhere(entity) {
                let is_moved = controller_moves(is_held, runtime);
                mover.follow_remote(runtime, transform, is_moved, entities.is_host());
                continue;
            }
            if runtime.state == CharacterMovementState::Ragdoll {
                mover.park(runtime, transform);
                continue;
            }
            if is_held {
                runtime.state = CharacterMovementState::ExternalControl;
                runtime.velocity_mps = Vec3::ZERO;
                mover.park(runtime, transform);
                continue;
            }
            if runtime.state == CharacterMovementState::ExternalControl {
                runtime.state = CharacterMovementState::Grounded;
                mover.snap_to(transform, Vec3::ZERO);
            }
            let known = &mover.simulation.characters[&entity];
            let place = (known.position, known.rotation);
            warn_if_moved_by_others(&mut self.warned_moved_by_others, entity, transform, place);
            let input = world.inputs.get(entity).cloned().unwrap_or_default();
            mover.advance(runtime, &input, &asked);
        }
    }
}

impl Mover<'_> {
    fn gravity_mps2(&self) -> f32 {
        GRAVITY_MPS2 * self.controller.gravity_scale
    }

    fn snap_to(&mut self, transform: &Transform, velocity_mps: Vec3) {
        self.simulation.edit_character(self.entity, |character| {
            character.position = transform.position;
            character.rotation = safe_normalize_quat(transform.rotation);
            character.velocity_mps = velocity_mps;
        });
    }

    fn park(&mut self, runtime: &mut CharacterControllerRuntime, transform: &Transform) {
        // Only what is named here outlives the parking: timers, contacts and blocked velocity belong to the walk it left.
        *runtime = CharacterControllerRuntime {
            state: runtime.state,
            velocity_mps: runtime.velocity_mps,
            ground_travel_m: runtime.ground_travel_m,
            using_crouch_shape: runtime.using_crouch_shape,
            ..CharacterControllerRuntime::default()
        };
        (self.simulation).edit_character(self.entity, |character| character.is_present = false);
        self.snap_to(transform, runtime.velocity_mps);
    }

    /// Others still bump into a character that another machine steers. What it presses against there gives way here,
    /// where this machine decides how things move.
    fn follow_remote(
        &mut self,
        runtime: &CharacterControllerRuntime,
        transform: &Transform,
        is_moved: bool,
        is_host: bool,
    ) {
        const PRESSING_MPS: f32 = 0.1;
        (self.simulation).edit_character(self.entity, |character| {
            character.is_crouching = runtime.using_crouch_shape;
            character.is_present = is_moved;
        });
        self.snap_to(transform, runtime.velocity_mps);
        if is_moved && is_host && runtime.blocked_velocity_mps.length() > PRESSING_MPS {
            let asked = runtime.velocity_mps + runtime.blocked_velocity_mps;
            let slide = Slide {
                way_m: vector(asked * self.delta_sec),
                is_touching: runtime.is_grounded,
                has_support: runtime.is_grounded,
                leaves_ground: false,
            };
            (self.simulation).slide_character(self.entity, &slide, self.layers, self.delta_sec);
            self.snap_to(transform, runtime.velocity_mps);
        }
    }

    /// What holds the character up, or nothing in a fall, a jump or on the edge of a drop. A character that had support
    /// keeps it while the ground is no further below than a step down, so a flight of stairs is one ground.
    fn find_support(
        &self,
        ground: Option<&crate::walker::Ground>,
        ground_velocity_mps: Vec3,
        surface_before: Option<SurfaceType>,
        direction: Vec3,
    ) -> Option<Support> {
        const SEPARATION_MPS: f32 = 0.1;
        const ABOVE_FEET_M: f64 = 0.1;
        let (simulation, entity, layers) = (&*self.simulation, self.entity, self.layers);
        let rise_mps = simulation.characters[&entity].velocity_mps.y - ground_velocity_mps.y;
        let stood_on = ground.filter(|ground| {
            !ground.is_steep
                && rise_mps < SEPARATION_MPS
                && !simulation.is_perched_on_edge(entity, ground, direction, layers)
        });
        if let Some(ground) = stood_on {
            return Some(Support {
                surface: ground.surface,
                is_touching: true,
            });
        }
        let step_down_m = self.controller.stick_to_floor_step_down_m.into();
        let slides_down = ground.is_some_and(|ground| ground.is_steep);
        surface_before
            .filter(|_| !slides_down)
            .filter(|_| simulation.has_ground_below(entity, ABOVE_FEET_M, step_down_m, layers))
            .map(|surface| Support {
                surface,
                is_touching: false,
            })
    }

    fn advance(
        &mut self,
        runtime: &mut CharacterControllerRuntime,
        input: &CharacterMoveInput,
        asked: &Asked,
    ) {
        let (entity, layers, delta_sec) = (self.entity, self.layers, self.delta_sec);
        let gets_up = runtime.state == CharacterMovementState::RecoveringFromRagdoll;
        let (direction, input_share) = resolve_input(input, gets_up);
        (self.simulation).edit_character(entity, |character| character.is_present = true);
        let start = self.simulation.characters[&entity].position;

        let ground = (self.simulation).find_ground(entity, runtime.is_grounded, layers);
        let travel = (ground.as_ref()).map_or(Vector::ZERO, |ground| {
            self.simulation.travel_of(ground, delta_sec)
        });
        let carrying_mps = vec3_of(travel / f64::from(delta_sec));
        let surface_before = runtime.is_grounded.then_some(runtime.ground_surface);
        let support = self.find_support(ground.as_ref(), carrying_mps, surface_before, direction);
        let touched = support.filter(|support| support.is_touching);
        let carrier = ground.as_ref().filter(|_| touched.is_some());
        let travel = if carrier.is_some() {
            travel
        } else {
            Vector::ZERO
        };
        (self.simulation).carry_character(entity, carrier, travel, layers);

        runtime.coyote_remaining_sec = if support.is_some() {
            self.controller.coyote_time_sec
        } else {
            (runtime.coyote_remaining_sec - delta_sec).max(0.0)
        };
        let is_pressed = asked.jumps.contains(&entity) && !gets_up;
        let wants_jump = self.update_jump_timers(runtime, is_pressed, support.is_some());
        self.update_crouch(runtime, input.crouch && support.is_some());

        let animation_turn_rad = asked.turns_rad.get(&entity).copied();
        let root_motion = asked.root_motions.get(&entity);
        if let Some((_, turn_rad)) = root_motion {
            self.turn_by(*turn_rad);
        }
        let previous = self.simulation.characters[&entity].velocity_mps;
        // Feet push off and gravity rests only where they touch.
        let ground_mps = if touched.is_some() {
            carrying_mps
        } else {
            Vec3::ZERO
        };
        let horizontal = match root_motion {
            Some((way, _)) if !runtime.is_launched => *way * (1.0 / delta_sec),
            _ => self.accelerate(
                input,
                (direction, input_share),
                animation_turn_rad,
                touched.map(|support| support.surface),
                previous - ground_mps,
            ),
        };

        let gravity_mps2 = self.gravity_mps2();
        // Half a tick of gravity: the character then flies the same arc at every tick rate.
        let take_off = |rise_mps: f32| rise_mps + 0.5 * gravity_mps2 * delta_sec;
        let launch = asked.launches.get(&entity);
        let can_jump = support.is_some() || runtime.coyote_remaining_sec > 0.0;
        let jumps = launch.is_none() && wants_jump && can_jump && !runtime.using_crouch_shape;
        let mut velocity = Vec3::new(
            ground_mps.x + horizontal.x,
            0.0,
            ground_mps.z + horizontal.z,
        );
        if let Some(launch) = launch {
            velocity = launch.velocity_mps;
            if launch.keep_horizontal {
                velocity += Vec3::new(previous.x, 0.0, previous.z);
            }
            velocity.y = take_off(velocity.y);
        } else if jumps {
            velocity.y = take_off(ground_mps.y + self.controller.jump_velocity_mps);
        } else if touched.is_some() {
            velocity.y = ground_mps.y;
        } else {
            velocity.y = previous.y + gravity_mps2 * delta_sec;
        }
        let leaves_ground = jumps || (launch.is_some() && velocity.y > ground_mps.y);
        if leaves_ground {
            runtime.jump_buffer_remaining_sec = 0.0;
            runtime.coyote_remaining_sec = 0.0;
            runtime.jump_takeoff_remaining_sec = 0.0;
        }

        let slide = Slide {
            way_m: vector((velocity - ground_mps) * delta_sec),
            is_touching: touched.is_some(),
            has_support: support.is_some(),
            leaves_ground,
        };
        if let Some(character) = self.simulation.characters.get_mut(&entity) {
            character.velocity_mps = velocity;
        }
        (self.simulation).slide_character(entity, &slide, layers, delta_sec);
        if root_motion.is_none()
            && let Some(facing) = wanted_facing(input, direction, input_share, gets_up)
        {
            self.turn_toward(facing, animation_turn_rad);
        }

        let character = &self.simulation.characters[&entity];
        let moved_mps = (character.position.offset_from(start)).as_vec3() * (1.0 / delta_sec);
        // A ceiling stopped it.
        if velocity.y > 0.0 && moved_mps.y < velocity.y {
            velocity.y = moved_mps.y.max(0.0);
        }
        if let Some(character) = self.simulation.characters.get_mut(&entity) {
            character.velocity_mps = velocity;
        }
        let stays_on_ground = support.is_some() && !leaves_ground;
        let ground = (self.simulation).find_ground(entity, stays_on_ground, layers);
        let weight_mps = self.controller.character_mass_kg * gravity_mps2 * delta_sec;
        let weight = vector(Vec3::UP * weight_mps);
        let pressed = ground.as_ref().filter(|_| !leaves_ground);
        self.simulation.weigh_on(entity, pressed, weight);
        // Also while the ground drops away faster than the character falls: it still sticks to that ground.
        let carrying_mps = pressed
            .filter(|ground| !ground.is_steep)
            .map_or(Vec3::ZERO, |ground| {
                vec3_of(self.simulation.travel_of(ground, delta_sec) / f64::from(delta_sec))
            });
        let surface_before = (support.filter(|_| !leaves_ground)).map(|support| support.surface);
        let support = self.find_support(ground.as_ref(), carrying_mps, surface_before, direction);
        store_results(
            runtime,
            &TickResult {
                asked_mps: velocity,
                moved_mps,
                carrying_mps,
                support,
                leaves_ground,
                delta_sec,
            },
        );
        runtime.is_launched = (launch.is_some() || runtime.is_launched) && !runtime.is_grounded;
    }

    fn update_jump_timers(
        &self,
        runtime: &mut CharacterControllerRuntime,
        is_pressed: bool,
        has_support: bool,
    ) -> bool {
        const TICK_ROUNDING_SEC: f32 = 1e-4;
        let is_free = is_pressed && runtime.jump_takeoff_remaining_sec <= 0.0;
        let pushes_off = is_free && has_support && self.controller.jump_takeoff_delay_sec > 0.0;
        let mut goes_off = is_free && !pushes_off;
        if pushes_off {
            runtime.jump_takeoff_remaining_sec = self.controller.jump_takeoff_delay_sec;
        }
        if runtime.jump_takeoff_remaining_sec > 0.0 {
            runtime.jump_takeoff_remaining_sec -= self.delta_sec;
            if runtime.jump_takeoff_remaining_sec <= TICK_ROUNDING_SEC {
                runtime.jump_takeoff_remaining_sec = 0.0;
                goes_off = true;
            }
        }
        runtime.jump_buffer_remaining_sec = if goes_off {
            self.controller.jump_buffer_time_sec
        } else {
            (runtime.jump_buffer_remaining_sec - self.delta_sec).max(0.0)
        };
        goes_off || runtime.jump_buffer_remaining_sec > 0.0
    }

    fn update_crouch(&mut self, runtime: &mut CharacterControllerRuntime, wants_crouch: bool) {
        let has_room = || self.simulation.has_room_to_stand(self.entity, self.layers);
        if wants_crouch != runtime.using_crouch_shape && (wants_crouch || has_room()) {
            runtime.using_crouch_shape = wants_crouch;
            (self.simulation).edit_character(self.entity, |character| {
                character.is_crouching = wants_crouch;
            });
        }
    }

    fn rotation(&self) -> Quat {
        self.simulation.characters[&self.entity].rotation
    }

    fn turn_by(&mut self, yaw_rad: f32) {
        if let Some(character) = self.simulation.characters.get_mut(&self.entity) {
            let turned = Quat::from_axis_angle(Vec3::UP, yaw_rad) * character.rotation;
            character.rotation = safe_normalize_quat(turned);
        }
    }

    fn turn_toward(&mut self, facing: Vec3, animation_turn_rad: Option<f32>) {
        let remaining_rad = yaw_rad_of(self.rotation().inverse() * facing);
        let rate = self.controller.turn_speed_deg_per_sec.to_radians();
        let own_step = facing_turn_step_rad(remaining_rad, rate, self.delta_sec);
        let blend = self.controller.turn_follows_animation_blend;
        self.turn_by(animation_turn_rad.map_or(own_step, |turn_rad| {
            step_following_animation(remaining_rad, own_step, turn_rad, blend)
        }));
    }

    /// The horizontal velocity over the ground.
    fn accelerate(
        &self,
        input: &CharacterMoveInput,
        (direction, input_share): (Vec3, f32),
        animation_turn_rad: Option<f32>,
        surface: Option<SurfaceType>,
        current_mps: Vec3,
    ) -> Vec3 {
        let controller = &self.controller;
        let rotation = self.rotation();
        let direction = if animation_turn_rad.is_some() && input.facing_yaw_rad.is_none() {
            follow_facing(direction, rotation, controller.turn_follows_animation_blend)
        } else {
            direction
        };
        let mut limits = GroundMoveLimits {
            acceleration_mps2: controller.air_control_acceleration_mps2,
            deceleration_mps2: controller.air_control_acceleration_mps2,
            ..GroundMoveLimits::default()
        };
        if let Some(surface) = surface {
            let traction = (self.surfaces.of(surface).traction_scale).clamp(0.15, 1.5);
            limits = ground_move_limits_of(controller, input);
            limits.acceleration_mps2 *= traction;
            limits.deceleration_mps2 *= traction;
            limits.full_speed_sec /= traction;
        }
        let desired = direction * (input.move_speed_mps.max(0.0) * input_share);
        let facing = rotation * yaw_forward(0.0);
        let next = step_ground_velocity(
            Vec2::new(current_mps.x, current_mps.z),
            Vec2::new(desired.x, desired.z),
            (Vec2::new(facing.x, facing.z) + yaw_forward_xz(0.0) * 1e-6).normalize(),
            input_share > 0.01,
            &limits,
            self.delta_sec,
        );
        Vec3::new(next.x, 0.0, next.y)
    }
}

/// The direction and how far the stick is pushed.
fn resolve_input(input: &CharacterMoveInput, gets_up: bool) -> (Vec3, f32) {
    let asked = input.world_move_input();
    let length = asked.length();
    if gets_up || length <= 1e-4 {
        (Vec3::ZERO, 0.0)
    } else {
        (asked * (1.0 / length), length.min(1.0))
    }
}

/// The direction the character turns toward this tick, or nothing when it keeps its facing.
fn wanted_facing(
    input: &CharacterMoveInput,
    direction: Vec3,
    input_share: f32,
    gets_up: bool,
) -> Option<Vec3> {
    if gets_up {
        return None;
    }
    (input.facing_yaw_rad)
        .map(|yaw| yaw_forward(yaw.0))
        .or_else(|| (input_share > 0.05).then_some(direction))
}

fn step_following_animation(remaining_rad: f32, own_step: f32, turn_rad: f32, blend: f32) -> f32 {
    const OWN_SHARE: f32 = 0.1;
    const REVERSAL_RAD: f32 = PI * 0.75;
    let turns_right_way = turn_rad * remaining_rad >= 0.0;
    let animation_step = if turns_right_way {
        turn_rad.clamp(remaining_rad.min(0.0), remaining_rad.max(0.0))
    } else if remaining_rad.abs() < REVERSAL_RAD {
        0.0
    } else {
        turn_rad
    };
    let step = own_step + (animation_step - own_step) * blend.clamp(0.0, 1.0);
    let slowest = own_step * OWN_SHARE;
    if step * remaining_rad >= 0.0 && step.abs() < slowest.abs() {
        slowest
    } else {
        step
    }
}

fn follow_facing(direction: Vec3, rotation: Quat, blend: f32) -> Vec3 {
    let off_rad = yaw_rad_of(rotation.inverse() * direction);
    if off_rad.abs() > PI * 0.5 {
        return direction;
    }
    let kept_rad = off_rad * (1.0 - blend.clamp(0.0, 1.0));
    rotation * (yaw_forward(kept_rad) * Vec2::new(direction.x, direction.z).length())
}

struct TickResult {
    asked_mps: Vec3,
    moved_mps: Vec3,
    carrying_mps: Vec3,
    support: Option<Support>,
    leaves_ground: bool,
    delta_sec: f32,
}

fn store_results(runtime: &mut CharacterControllerRuntime, moved: &TickResult) {
    const BLOCKED_HALF_LIFE_SEC: f32 = 0.05;
    let delta_sec = moved.delta_sec;
    runtime.ground_velocity_mps = moved.carrying_mps;
    runtime.ground_travel_m += moved.carrying_mps.as_dvec3() * f64::from(delta_sec);
    let mut blocked = moved.asked_mps - moved.moved_mps;
    blocked.y = 0.0;
    let kept = (-delta_sec / BLOCKED_HALF_LIFE_SEC).exp2();
    runtime.blocked_velocity_mps = blocked * (1.0 - kept) + runtime.blocked_velocity_mps * kept;
    runtime.velocity_mps = moved.asked_mps - runtime.blocked_velocity_mps;
    let flat_speed = |velocity: Vec3| velocity.x.hypot(velocity.z);
    runtime.speed_over_ground_mps = flat_speed(moved.asked_mps - moved.carrying_mps)
        .min(flat_speed(runtime.move_velocity_mps()));
    runtime.is_grounded = moved.support.is_some();
    runtime.ground_surface = (moved.support).map_or(SurfaceType::default(), |it| it.surface);

    if runtime.state != CharacterMovementState::RecoveringFromRagdoll {
        let is_rising = !runtime.is_grounded && moved.asked_mps.y > 0.25;
        runtime.state = if moved.leaves_ground || is_rising {
            CharacterMovementState::Jumping
        } else if !runtime.is_grounded {
            CharacterMovementState::Falling
        } else if runtime.using_crouch_shape {
            CharacterMovementState::Crouching
        } else {
            CharacterMovementState::Grounded
        };
    }
}
