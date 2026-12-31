//! What a tick does with characters: input, jumps, launches and root motion become a velocity, the velocity a move.

use std::collections::{BTreeMap, BTreeSet};
use std::f32::consts::PI;

use plana_core::ground_motion::{GroundMoveLimits, facing_turn_step_rad, step_ground_velocity};
use plana_core::math::{Quat, Vec2, Vec3, yaw_forward, yaw_forward_xz, yaw_rad_of};
use plana_world::SystemParam;
use plana_world::components::{GlobalOutOfSight, Transform};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::world::params::{Res, Steering, Taker};
use rapier3d_f64::prelude::Vector;
use rayon::prelude::*;

use crate::bodies::Simulation;
use crate::character::{
    CharacterExternalControl, CharacterMoveInput, CharacterMovement, CharacterMovementRuntime,
    CharacterMovementState, ground_move_limits_of,
};
use crate::components::PhysicsKey;
use crate::convert::vector;
use crate::layers::Layers;
use crate::physics_world::{GRAVITY_MPS2, PhysicsWorld};
use crate::ragdoll::RagdollRuntime;
use crate::requests::{
    CharacterAnimationTurnRequest, CharacterJumpRequest, CharacterLaunchRequest,
    CharacterRootMotionRequest,
};
use crate::surface::{SurfaceMaterialsParams, SurfaceType};
use crate::systems::warn_if_moved_by_others;
use crate::walker::{Presence, Slide, Walk, Walked};

#[derive(SystemParam)]
#[system_param(key = PhysicsKey)]
pub struct Characters<'w> {
    steering: Steering<'w>,
    surfaces: Res<'w, SurfaceMaterialsParams>,
    movements: Query<'w, &'static CharacterMovement>,
    inputs: Query<'w, &'static CharacterMoveInput>,
    held: Query<'w, &'static CharacterExternalControl>,
    out_of_sight: Query<'w, &'static GlobalOutOfSight>,
    ragdolls: Query<'w, &'static RagdollRuntime>,
    transforms: Query<'w, &'static Transform>,
    runtimes: Query<'w, &'static mut CharacterMovementRuntime>,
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
struct Requests {
    jumps: BTreeSet<EntityId>,
    launches: BTreeMap<EntityId, CharacterLaunchRequest>,
    /// The displacement and the turn.
    root_motions: BTreeMap<EntityId, (Vec3, f32)>,
    turns_rad: BTreeMap<EntityId, f32>,
}

impl CharacterRequests<'_> {
    fn take(&mut self, entities: &Entities) -> Requests {
        let mut requests = Requests::default();
        for jump in self.jumps.take() {
            requests.jumps.extend(entities.resolve(&jump.target));
        }
        for launch in self.launches.take() {
            if let Some(entity) = entities.resolve(&launch.target) {
                requests.launches.insert(entity, launch);
            }
        }
        for motion in self.root_motions.take() {
            if let Some(entity) = entities.resolve(&motion.target) {
                let (displacement_m, turn_rad) = requests.root_motions.entry(entity).or_default();
                *displacement_m += motion.world_delta_m;
                *turn_rad += motion.yaw_delta_rad;
            }
        }
        for turn in self.turns.take() {
            if let Some(entity) = entities.resolve(&turn.target) {
                *requests.turns_rad.entry(entity).or_default() += turn.yaw_delta_rad;
            }
        }
        requests
    }
}

/// A ragdoll or another system can move the entity instead; the character then has no collision of its own.
pub(crate) fn physics_moves(is_held: bool, runtime: &CharacterMovementRuntime) -> bool {
    use CharacterMovementState::{ExternalControl, Ragdoll};
    !is_held && !matches!(runtime.state, ExternalControl | Ragdoll)
}

/// What it leaves behind there must not come back with it.
fn go_out_of_sight(runtime: &mut CharacterMovementRuntime, velocity_mps: Vec3) {
    *runtime = CharacterMovementRuntime {
        state: runtime.state,
        velocity_mps,
        speed_over_ground_mps: velocity_mps.x.hypot(velocity_mps.z),
        is_grounded: true,
        ground_surface: runtime.ground_surface,
        ground_travel_m: runtime.ground_travel_m,
        using_crouch_shape: runtime.using_crouch_shape,
        ..CharacterMovementRuntime::default()
    };
}

/// What holds a character up.
#[derive(Clone, Copy)]
struct Support {
    surface: SurfaceType,
    /// Not on the way down to the next stair.
    is_touching: bool,
}

/// What the character stands on at the start of a tick.
struct Footing {
    support: Option<Support>,
    /// Where feet push off and gravity rests.
    touched: Option<SurfaceType>,
    /// Zero without touch.
    ground_mps: Vec3,
    /// Of the last tick. Ground that sets off takes along what stands on it, unless it is loose itself.
    ground_before_mps: Vec3,
}

/// What a character is told to do in one tick.
struct Intent<'a> {
    input: &'a CharacterMoveInput,
    direction: Vec3,
    input_share: f32,
    launch: Option<&'a CharacterLaunchRequest>,
    /// The displacement and the turn.
    root_motion: Option<(Vec3, f32)>,
    animation_turn_rad: Option<f32>,
}

/// The velocity with which a character starts its move.
struct Departure {
    velocity_mps: Vec3,
    leaves_ground: bool,
}

/// One character in one tick.
struct Mover<'a> {
    walk: Walk<'a>,
    surfaces: &'a SurfaceMaterialsParams,
    movement: &'a CharacterMovement,
    delta_sec: f32,
}

/// Somebody who walks in this tick, and what it takes.
struct Walker {
    entity: EntityId,
    movement: CharacterMovement,
    input: CharacterMoveInput,
    runtime: CharacterMovementRuntime,
}

impl PhysicsWorld {
    /// Comes after the step of the bodies: before it, a lift on its way down still stands where the character has to go.
    pub(crate) fn step_characters(
        &mut self,
        entities: &Entities,
        mut world: Characters,
        delta_sec: f32,
    ) {
        let requests = world.requests.take(entities);
        let every: Vec<EntityId> = self.simulation.characters.keys().copied().collect();
        let mut walkers = Vec::with_capacity(every.len());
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
            let Some(movement) = world.movements.get(entity).filter(|it| it.enabled) else {
                continue;
            };
            let Some(transform) = world.transforms.get(entity) else {
                continue;
            };
            let is_held = world.held.contains(entity);
            if world.steering.is_elsewhere(entity) {
                let is_moved = physics_moves(is_held, runtime);
                let is_pressing = is_moved && entities.is_host();
                self.follow_remote(
                    entity,
                    runtime,
                    transform,
                    (is_moved, is_pressing),
                    delta_sec,
                );
                continue;
            }
            let simulation = &mut self.simulation;
            if runtime.state == CharacterMovementState::Ragdoll {
                simulation.park_character(entity, runtime, transform, Presence::Fallen);
                continue;
            }
            if is_held {
                runtime.state = CharacterMovementState::ExternalControl;
                runtime.velocity_mps = Vec3::ZERO;
                simulation.park_character(entity, runtime, transform, Presence::Held);
                continue;
            }
            if runtime.state == CharacterMovementState::ExternalControl {
                runtime.state = CharacterMovementState::Grounded;
                simulation.snap_character(entity, transform, Vec3::ZERO);
            }
            if world.out_of_sight.contains(entity) {
                let from = simulation.characters[&entity].position;
                go_out_of_sight(
                    runtime,
                    transform.position.offset_from(from).as_vec3() / delta_sec,
                );
                simulation.follow_out_of_sight(entity, transform);
                continue;
            }
            if simulation.characters[&entity].presence == Presence::OutOfSight {
                simulation.follow_out_of_sight(entity, transform);
                simulation.land_character(entity, &self.layers);
                runtime.is_grounded = true;
            }
            let known = &simulation.characters[&entity];
            let place = (known.position, known.rotation);
            warn_if_moved_by_others(&mut self.warned_moved_by_others, entity, transform, place);
            walkers.push(Walker {
                entity,
                movement: movement.clone(),
                input: world.inputs.get(entity).cloned().unwrap_or_default(),
                runtime: runtime.clone(),
            });
        }
        let steps = Steps {
            requests: &requests,
            surfaces: &world.surfaces,
            layers: &self.layers,
            delta_sec,
        };
        steps.run(&mut self.simulation, &mut walkers);
        for walker in walkers {
            if let Some(runtime) = world.runtimes.get_mut(walker.entity) {
                *runtime = walker.runtime;
            }
        }
    }

    /// Others still bump into a character that another machine steers. What it presses against there gives way here,
    /// where this machine decides how things move.
    fn follow_remote(
        &mut self,
        entity: EntityId,
        runtime: &CharacterMovementRuntime,
        transform: &Transform,
        (is_moved, is_pressing): (bool, bool),
        delta_sec: f32,
    ) {
        const PRESSING_MPS: f32 = 0.1;
        let presence = match runtime.state {
            CharacterMovementState::Ragdoll => Presence::Fallen,
            _ if is_moved => Presence::Walks,
            _ => Presence::Held,
        };
        let simulation = &mut self.simulation;
        simulation.edit_character(entity, |character| {
            character.is_crouching = runtime.using_crouch_shape;
            character.presence = presence;
        });
        simulation.snap_character(entity, transform, runtime.velocity_mps);
        if is_pressing && runtime.blocked_velocity_mps.length() > PRESSING_MPS {
            let wanted_mps = runtime.velocity_mps + runtime.blocked_velocity_mps;
            let slide = Slide {
                displacement_m: vector(wanted_mps * delta_sec),
                has_support: runtime.is_grounded,
                climbs_steps: true,
                leaves_ground: false,
            };
            let walk = simulation.begin_walk(entity, &self.layers);
            let walked = walk.map(|mut walk| {
                walk.slide_character(&slide, delta_sec);
                walk.finish()
            });
            if let Some(walked) = walked {
                simulation.finish_walk(walked);
            }
            simulation.snap_character(entity, transform, runtime.velocity_mps);
        }
    }
}

impl Simulation {
    fn snap_character(&mut self, entity: EntityId, transform: &Transform, velocity_mps: Vec3) {
        self.edit_character(entity, |character| {
            character.position = transform.position;
            character.rotation = transform.rotation.normalize();
            character.velocity_mps = velocity_mps;
            character.pushed = Vector::ZERO;
        });
    }

    fn park_character(
        &mut self,
        entity: EntityId,
        runtime: &mut CharacterMovementRuntime,
        transform: &Transform,
        presence: Presence,
    ) {
        // Only what is named here outlives the parking: timers, contacts and blocked velocity belong to the walk it left.
        *runtime = CharacterMovementRuntime {
            state: runtime.state,
            velocity_mps: runtime.velocity_mps,
            ground_travel_m: runtime.ground_travel_m,
            using_crouch_shape: runtime.using_crouch_shape,
            ..CharacterMovementRuntime::default()
        };
        self.edit_character(entity, |character| character.presence = presence);
        self.snap_character(entity, transform, runtime.velocity_mps);
    }
}

/// What all steps of a tick have in common.
struct Steps<'a> {
    requests: &'a Requests,
    surfaces: &'a SurfaceMaterialsParams,
    layers: &'a Layers,
    delta_sec: f32,
}

impl Steps<'_> {
    /// Who has nobody and nothing loose around walks at the same time as the others like that. The rest come after
    /// them, one by one, as each finds the way that the ones before left.
    fn run(&self, simulation: &mut Simulation, walkers: &mut [Walker]) {
        const FEWEST_FOR_A_THREAD: usize = 8;
        let shared = &*simulation;
        let walk_alone = |walker: &mut Walker| {
            let has_company = shared.has_company(walker.entity, self.reach_m(walker));
            (!has_company).then(|| self.walk(shared, walker)).flatten()
        };
        let walkers_at_once = walkers.par_iter_mut();
        let walked: Vec<_> = walkers_at_once
            .with_min_len(FEWEST_FOR_A_THREAD)
            .map(walk_alone)
            .collect();
        let has_dynamic_bodies = simulation.has_dynamic_bodies();
        let mut in_company = Vec::new();
        for (walker, walked) in walkers.iter_mut().zip(walked) {
            match walked {
                Some(walked) => simulation.finish_walk(walked),
                None => in_company.push(walker),
            }
        }
        for walker in in_company {
            if has_dynamic_bodies {
                simulation.meet_bodies(walker.entity, self.layers, self.delta_sec);
            }
            if let Some(walked) = self.walk(simulation, walker) {
                simulation.finish_walk(walked);
            }
        }
    }

    /// Two who are further apart than this cannot meet in the tick.
    fn reach_m(&self, walker: &Walker) -> f64 {
        const SPARE_M: f32 = 1.0;
        let entity = walker.entity;
        let runtime = &walker.runtime;
        let launch = self.requests.launches.get(&entity);
        let speeds_mps = [
            runtime.velocity_mps.length(),
            runtime.ground_velocity_mps.length(),
            walker.input.move_speed_mps.max(0.0),
            launch.map_or(0.0, |launch| launch.velocity_mps.length()),
        ];
        let animated_m = self.requests.root_motions.get(&entity);
        let animated_m = animated_m.map_or(0.0, |(displacement_m, _)| displacement_m.length());
        let way_m = speeds_mps.iter().sum::<f32>() * self.delta_sec + animated_m;
        (2.0 * way_m + SPARE_M).into()
    }

    fn walk(&self, simulation: &Simulation, walker: &mut Walker) -> Option<Walked> {
        let mut mover = Mover {
            walk: simulation.begin_walk(walker.entity, self.layers)?,
            surfaces: self.surfaces,
            movement: &walker.movement,
            delta_sec: self.delta_sec,
        };
        mover.advance(
            walker.entity,
            &mut walker.runtime,
            &walker.input,
            self.requests,
        );
        Some(mover.walk.finish())
    }
}

impl Mover<'_> {
    fn gravity_mps2(&self) -> f32 {
        GRAVITY_MPS2 * self.movement.gravity_scale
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
        let rise_mps = self.walk.character.velocity_mps.y - ground_velocity_mps.y;
        let stood_on = ground.filter(|ground| {
            !ground.is_steep
                && rise_mps < SEPARATION_MPS
                && !self.walk.is_perched_on_edge(ground, direction)
        });
        if let Some(ground) = stood_on {
            return Some(Support {
                surface: ground.surface,
                is_touching: true,
            });
        }
        let step_down_m = self.movement.stick_to_floor_step_down_m.into();
        let slides_down = ground.is_some_and(|ground| ground.is_steep);
        surface_before
            .filter(|_| !slides_down)
            .filter(|_| self.walk.has_ground_below(ABOVE_FEET_M, step_down_m))
            .map(|surface| Support {
                surface,
                is_touching: false,
            })
    }

    fn advance(
        &mut self,
        entity: EntityId,
        runtime: &mut CharacterMovementRuntime,
        input: &CharacterMoveInput,
        requests: &Requests,
    ) {
        // The animation of a standing character moves it no faster.
        const SWAY_MPS: f32 = 0.3;
        let gets_up = runtime.state == CharacterMovementState::RecoveringFromRagdoll;
        let (direction, input_share) = resolve_input(input, gets_up);
        let intent = Intent {
            input,
            direction,
            input_share,
            launch: requests.launches.get(&entity),
            root_motion: requests.root_motions.get(&entity).copied(),
            animation_turn_rad: requests.turns_rad.get(&entity).copied(),
        };
        self.walk.character.presence = Presence::Walks;
        let start = self.walk.character.position;

        // A clip that brakes still walks on after the stick is let go.
        let way = match intent.root_motion {
            Some((displacement_m, _)) if input_share <= 0.0 => displacement_m,
            _ => direction,
        };
        let footing = self.ride_ground(runtime, way);
        let has_support = footing.support.is_some();
        runtime.coyote_remaining_sec = if has_support {
            self.movement.coyote_time_sec
        } else {
            (runtime.coyote_remaining_sec - self.delta_sec).max(0.0)
        };
        let is_pressed = requests.jumps.contains(&entity) && !gets_up;
        let wants_jump = self.update_jump_timers(runtime, is_pressed, has_support);
        self.update_crouch(runtime, input.crouch && has_support);
        if let Some((_, turn_rad)) = intent.root_motion {
            self.turn_by(turn_rad);
        }

        if direction.dot(runtime.blocked_velocity_mps) < 0.0 {
            // Turned away from a wall, it need not brake the speed that the wall already held back.
            let held_back_mps = std::mem::take(&mut runtime.blocked_velocity_mps);
            self.set_velocity(self.walk.character.velocity_mps - held_back_mps);
        }
        let departure = self.choose_velocity(runtime, &intent, &footing, wants_jump);
        if departure.leaves_ground {
            runtime.jump_buffer_remaining_sec = 0.0;
            runtime.coyote_remaining_sec = 0.0;
            runtime.jump_takeoff_remaining_sec = 0.0;
        }
        let velocity_mps = departure.velocity_mps - footing.ground_mps;
        let has_way = input_share > 0.0 && !runtime.is_way_closed;
        let slide = Slide {
            displacement_m: vector(velocity_mps * self.delta_sec),
            has_support,
            climbs_steps: has_way || velocity_mps.x.hypot(velocity_mps.z) > SWAY_MPS,
            leaves_ground: departure.leaves_ground,
        };
        self.set_velocity(departure.velocity_mps);
        self.walk.slide_character(&slide, self.delta_sec);
        if intent.root_motion.is_none()
            && let Some(facing) = wanted_facing(input, direction, input_share, gets_up)
        {
            self.turn_toward(facing, intent.animation_turn_rad);
        }

        let end = self.walk.character.position;
        let moved_mps = end.offset_from(start).as_vec3() * (1.0 / self.delta_sec);
        let result = self.settle(&departure, moved_mps, footing.support, way);
        store_results(runtime, &result);
        // Looked at only while it does not get ahead: a look costs time.
        let gets_ahead = runtime.speed_over_ground_mps > 0.5 * input.move_speed_mps * input_share;
        runtime.is_way_closed =
            runtime.is_grounded && !gets_ahead && self.walk.is_way_closed(direction);
        let braking_m = self.braking_m(runtime, &intent);
        runtime.wall_ahead_m = (input_share > 0.0 && runtime.is_grounded && braking_m > 0.0)
            .then(|| self.walk.wall_ahead_m(direction, braking_m))
            .flatten();
        runtime.is_launched =
            (intent.launch.is_some() || runtime.is_launched) && !runtime.is_grounded;
    }

    fn wall_deceleration_mps2(&self, intent: &Intent) -> f32 {
        intent.input.move_speed_mps * intent.input_share / self.movement.wall_stop_sec
    }

    /// How far off a wall makes the character brake.
    fn braking_m(&self, runtime: &CharacterMovementRuntime, intent: &Intent) -> f32 {
        // What it brakes for stays in sight, also once it stands there.
        const REACH_WHILE_BRAKING: f32 = 1.5;
        const LEAST_REACH_M: f32 = 0.05;
        let deceleration_mps2 = self.wall_deceleration_mps2(intent);
        if self.movement.wall_stop_sec <= 0.0 || deceleration_mps2 <= 0.0 {
            return 0.0;
        }
        let speed_mps = runtime.speed_over_ground_mps;
        let braking_m = speed_mps * speed_mps / (2.0 * deceleration_mps2);
        let is_braking = runtime.wall_ahead_m.is_some();
        (braking_m * if is_braking { REACH_WHILE_BRAKING } else { 1.0 }).max(LEAST_REACH_M)
    }

    /// Finds the ground under the character and moves the character along with it.
    fn ride_ground(&mut self, runtime: &CharacterMovementRuntime, direction: Vec3) -> Footing {
        let delta_sec = self.delta_sec;
        let ground = self.walk.find_ground(runtime.is_grounded);
        let travel = (ground.as_ref()).map_or(Vector::ZERO, |ground| {
            self.walk.travel_of(ground, delta_sec)
        });
        let carrying_mps = (travel / f64::from(delta_sec)).as_vec3();
        let surface_before = runtime.is_grounded.then_some(runtime.ground_surface);
        let support = self.find_support(ground.as_ref(), carrying_mps, surface_before, direction);
        let touched = support.filter(|support| support.is_touching);
        let carrier = ground.as_ref().filter(|_| touched.is_some());
        let (travel, ground_mps) = if carrier.is_some() {
            (travel, carrying_mps)
        } else {
            (Vector::ZERO, Vec3::ZERO)
        };
        let is_firm = carrier.is_some_and(|ground| !self.walk.is_loose(ground));
        let ground_before_mps = if runtime.is_grounded && is_firm {
            runtime.ground_velocity_mps
        } else {
            ground_mps
        };
        self.walk.carry_character(carrier, travel);
        Footing {
            support,
            touched: touched.map(|support| support.surface),
            ground_mps,
            ground_before_mps,
        }
    }

    fn choose_velocity(
        &self,
        runtime: &CharacterMovementRuntime,
        intent: &Intent,
        footing: &Footing,
        wants_jump: bool,
    ) -> Departure {
        let ground_mps = footing.ground_mps;
        let previous = self.walk.character.velocity_mps;
        let horizontal = match intent.root_motion {
            Some((displacement_m, _)) if !runtime.is_launched => {
                displacement_m * (1.0 / self.delta_sec)
            }
            _ => {
                let own_mps = previous - footing.ground_before_mps;
                let next_mps = self.accelerate(intent, footing.touched, own_mps);
                let too_fast_mps = runtime.wall_ahead_m.map_or(0.0, |wall_m| {
                    let max_mps = (2.0 * self.wall_deceleration_mps2(intent) * wall_m).sqrt();
                    (next_mps.dot(intent.direction) - max_mps).max(0.0)
                });
                next_mps - intent.direction * too_fast_mps
            }
        };

        let gravity_mps2 = self.gravity_mps2();
        // Half a tick of gravity: the character then flies the same arc at every tick rate.
        let take_off = |rise_mps: f32| rise_mps + 0.5 * gravity_mps2 * self.delta_sec;
        let can_jump = footing.support.is_some() || runtime.coyote_remaining_sec > 0.0;
        let jumps =
            intent.launch.is_none() && wants_jump && can_jump && !runtime.using_crouch_shape;
        let mut velocity = Vec3::new(
            ground_mps.x + horizontal.x,
            0.0,
            ground_mps.z + horizontal.z,
        );
        if let Some(launch) = intent.launch {
            velocity = launch.velocity_mps;
            if launch.keep_horizontal {
                velocity += Vec3::new(previous.x, 0.0, previous.z);
            }
            velocity.y = take_off(velocity.y);
        } else if jumps {
            velocity.y = take_off(ground_mps.y + self.movement.jump_velocity_mps);
        } else if footing.touched.is_some() {
            velocity.y = ground_mps.y;
        } else {
            velocity.y = previous.y + gravity_mps2 * self.delta_sec;
        }
        Departure {
            velocity_mps: velocity,
            leaves_ground: jumps || (intent.launch.is_some() && velocity.y > ground_mps.y),
        }
    }

    /// Looks at the ground again after the move and presses on it.
    fn settle(
        &mut self,
        departure: &Departure,
        moved_mps: Vec3,
        support_before: Option<Support>,
        direction: Vec3,
    ) -> TickResult {
        let delta_sec = self.delta_sec;
        let leaves_ground = departure.leaves_ground;
        let mut velocity = departure.velocity_mps;
        // A ceiling stopped it.
        if velocity.y > 0.0 && moved_mps.y < velocity.y {
            velocity.y = moved_mps.y.max(0.0);
        }
        self.set_velocity(velocity);
        let support_before = support_before.filter(|_| !leaves_ground);
        let ground = self.walk.find_ground(support_before.is_some());
        let weight_mps = self.movement.character_mass_kg * self.gravity_mps2() * delta_sec;
        let weight = vector(Vec3::Y * weight_mps);
        let pressed = ground.as_ref().filter(|_| !leaves_ground);
        self.walk.weigh_on(pressed, weight);
        // Also while the ground drops away faster than the character falls: it still sticks to that ground.
        let carrying_mps = pressed
            .filter(|ground| !ground.is_steep)
            .map_or(Vec3::ZERO, |ground| {
                (self.walk.travel_of(ground, delta_sec) / f64::from(delta_sec)).as_vec3()
            });
        let surface_before = support_before.map(|support| support.surface);
        TickResult {
            wanted_mps: velocity,
            moved_mps,
            carrying_mps,
            support: self.find_support(ground.as_ref(), carrying_mps, surface_before, direction),
            leaves_ground,
            delta_sec,
        }
    }

    fn set_velocity(&mut self, velocity_mps: Vec3) {
        self.walk.character.velocity_mps = velocity_mps;
    }

    fn update_jump_timers(
        &self,
        runtime: &mut CharacterMovementRuntime,
        is_pressed: bool,
        has_support: bool,
    ) -> bool {
        const TICK_ROUNDING_SEC: f32 = 1e-4;
        let delay_sec = self.movement.jump_takeoff_delay_sec;
        if runtime.jump_takeoff_remaining_sec <= 0.0 && has_support && delay_sec > 0.0 {
            // A jump asked for in the air pushes off after the landing.
            if !is_pressed && runtime.jump_buffer_remaining_sec <= 0.0 {
                return false;
            }
            runtime.jump_buffer_remaining_sec = 0.0;
            runtime.jump_takeoff_remaining_sec = delay_sec;
        }
        if runtime.jump_takeoff_remaining_sec > 0.0 {
            runtime.jump_takeoff_remaining_sec -= self.delta_sec;
            if runtime.jump_takeoff_remaining_sec > TICK_ROUNDING_SEC {
                return false;
            }
            runtime.jump_takeoff_remaining_sec = 0.0;
            return true;
        }
        runtime.jump_buffer_remaining_sec = if is_pressed {
            self.movement.jump_buffer_time_sec
        } else {
            (runtime.jump_buffer_remaining_sec - self.delta_sec).max(0.0)
        };
        is_pressed || runtime.jump_buffer_remaining_sec > 0.0
    }

    fn update_crouch(&mut self, runtime: &mut CharacterMovementRuntime, wants_crouch: bool) {
        let has_room = || self.walk.has_room_to_stand();
        if wants_crouch != runtime.using_crouch_shape && (wants_crouch || has_room()) {
            runtime.using_crouch_shape = wants_crouch;
            self.walk.character.is_crouching = wants_crouch;
        }
    }

    fn rotation(&self) -> Quat {
        self.walk.character.rotation
    }

    fn turn_by(&mut self, yaw_rad: f32) {
        let turned = Quat::from_axis_angle(Vec3::Y, yaw_rad) * self.rotation();
        self.walk.character.rotation = turned.normalize();
    }

    fn turn_toward(&mut self, facing: Vec3, animation_turn_rad: Option<f32>) {
        let remaining_rad = yaw_rad_of(self.rotation().inverse() * facing);
        let rate = self.movement.turn_speed_deg_per_sec.to_radians();
        let own_step = facing_turn_step_rad(remaining_rad, rate, self.delta_sec);
        let blend = self.movement.turn_follows_animation_blend;
        self.turn_by(animation_turn_rad.map_or(own_step, |turn_rad| {
            step_following_animation(remaining_rad, own_step, turn_rad, blend)
        }));
    }

    /// The horizontal velocity over the ground.
    fn accelerate(&self, intent: &Intent, surface: Option<SurfaceType>, current_mps: Vec3) -> Vec3 {
        let &Intent {
            input,
            direction,
            input_share,
            animation_turn_rad,
            ..
        } = intent;
        let movement = &self.movement;
        let rotation = self.rotation();
        let direction = if animation_turn_rad.is_some() && input.facing_yaw_rad.is_none() {
            follow_facing(direction, rotation, movement.turn_follows_animation_blend)
        } else {
            direction
        };
        let mut limits = GroundMoveLimits {
            acceleration_mps2: movement.air_control_acceleration_mps2,
            deceleration_mps2: movement.air_control_acceleration_mps2,
            ..GroundMoveLimits::default()
        };
        if let Some(surface) = surface {
            let traction = (self.surfaces.of(surface).traction_scale).clamp(0.15, 1.5);
            limits = ground_move_limits_of(movement, input);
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
    let stick = input.world_move_input();
    let length = stick.length();
    if gets_up || length <= 1e-4 {
        (Vec3::ZERO, 0.0)
    } else {
        (stick * (1.0 / length), length.min(1.0))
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
    wanted_mps: Vec3,
    moved_mps: Vec3,
    carrying_mps: Vec3,
    support: Option<Support>,
    leaves_ground: bool,
    delta_sec: f32,
}

fn store_results(runtime: &mut CharacterMovementRuntime, moved: &TickResult) {
    const BLOCKED_HALF_LIFE_SEC: f32 = 0.05;
    let delta_sec = moved.delta_sec;
    runtime.ground_velocity_mps = moved.carrying_mps;
    runtime.ground_travel_m += moved.carrying_mps.as_dvec3() * f64::from(delta_sec);
    let mut blocked = moved.wanted_mps - moved.moved_mps;
    blocked.y = 0.0;
    let kept = (-delta_sec / BLOCKED_HALF_LIFE_SEC).exp2();
    runtime.blocked_velocity_mps = blocked * (1.0 - kept) + runtime.blocked_velocity_mps * kept;
    runtime.velocity_mps = moved.wanted_mps - runtime.blocked_velocity_mps;
    let flat_speed = |velocity: Vec3| velocity.x.hypot(velocity.z);
    runtime.speed_over_ground_mps = flat_speed(moved.wanted_mps - moved.carrying_mps)
        .min(flat_speed(runtime.move_velocity_mps()));
    runtime.is_grounded = moved.support.is_some();
    runtime.ground_surface = (moved.support).map_or(SurfaceType::default(), |it| it.surface);

    if runtime.state != CharacterMovementState::RecoveringFromRagdoll {
        let is_rising = !runtime.is_grounded && moved.wanted_mps.y > 0.25;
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
