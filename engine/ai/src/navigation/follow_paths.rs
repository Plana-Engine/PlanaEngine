//! Walks agents along their paths: it sets the move input of their characters.

use log::warn;
use plana_core::angle::Radians;
use plana_core::math::{Quat, Vec2, WorldPosition, yaw_rad_of};
use plana_physics::character::{
    CharacterCapsule, CharacterMoveInput, CharacterMovement, CharacterMovementRuntime,
    CharacterMovementState,
};
use plana_world::components::{GlobalOutOfSight, GlobalTransform, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::{Query, With};
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::{Res, Steering, Taker};

use super::components::{
    NavigationAgent, NavigationAgentRuntime, NavigationAgentStatus, NavigationMoveRequest,
    NavigationStopRequest, NavigationSurface,
};
use super::navigation_mesh::{Heights, NavigationMesh, NavigationMeshConfig};
use super::navigation_state::{MOST_OUTPOST_REACH_M, NavigationState, OUTPOST_REACH_M};

/// Corners stand off the walls by the agent's radius, so turning this early keeps it off them.
const CORNER_REACHED_M: f32 = 0.3;
/// A destination this close to the last one is the same target, which walks.
const SAME_TARGET_M: f64 = 1.0;

/// So many agents look for a new way in one tick because the mesh followed its area; the others go on for now.
const NEW_WAYS_IN_A_TICK: u32 = 4;

/// Farther below or above a corner it is on another floor.
const MAX_HEIGHT_OFF_PATH_M: f64 = 1.5;

type Agents<'w> = Query<
    'w,
    (
        EntityId,
        &'static NavigationAgent,
        &'static mut NavigationAgentRuntime,
        &'static GlobalTransform,
        Option<&'static mut CharacterMoveInput>,
        Option<&'static CharacterMovementRuntime>,
        Option<&'static GlobalOutOfSight>,
    ),
>;

pub(crate) fn follow_paths(
    entities: &Entities,
    steering: Steering,
    navigation: Res<NavigationState>,
    time: Res<FixedTime>,
    surfaces: Query<(), With<NavigationSurface>>,
    characters: Query<&CharacterMovement>,
    mut moves: Taker<NavigationMoveRequest>,
    mut stops: Taker<NavigationStopRequest>,
    mut agents: Agents,
) {
    let find_agent = |agents: &Agents, agent: &EntityRef, request: &str| {
        let found = (entities.resolve(agent)).filter(|&entity| agents.contains(entity));
        if found.is_none() {
            let id = agent.id;
            warn!("{request} dropped: entity {id} is not a NavigationAgent");
        }
        found.filter(|&entity| !steering.is_elsewhere(entity))
    };
    for request in moves.take() {
        let agent = find_agent(&agents, &request.agent, "NavigationMoveRequest");
        let agent = agent.and_then(|agent| agents.get_mut(agent));
        let Some((entity, _, agent, place, ..)) = agent else {
            continue;
        };
        let goes_on = agent.status == NavigationAgentStatus::Moving
            && agent.destination.distance_to(request.destination) <= SAME_TARGET_M;
        if !goes_on {
            agent.start_anew();
        }
        agent.status = NavigationAgentStatus::Moving;
        agent.destination = request.destination;
        agent.planned_mesh_version = None;
        if !std::mem::replace(&mut agent.checked_size, true)
            && let Some(character) = characters.get(entity)
        {
            warn_if_too_large(character.capsule(false, place.scale), &request.agent);
        }
    }
    for request in stops.take() {
        let agent = find_agent(&agents, &request.agent, "NavigationStopRequest");
        if let Some((_, _, agent, _, input, ..)) = agent.and_then(|agent| agents.get_mut(agent)) {
            agent.corners.clear();
            stop(agent, input, NavigationAgentStatus::Idle);
        }
    }

    let waits_for_mesh = !surfaces.is_empty() && (!navigation.is_built() || navigation.has_area());
    let mut new_ways_left = NEW_WAYS_IN_A_TICK;
    for (entity, settings, agent, place, input, character, out_of_sight) in &mut agents {
        if steering.is_elsewhere(entity) {
            continue;
        }
        let is_under_way = matches!(
            agent.status,
            NavigationAgentStatus::Moving | NavigationAgentStatus::Unreachable
        );
        let is_way_old = agent.planned_mesh_version != Some(navigation.mesh_version());
        let can_wait = agent
            .planned_mesh_version
            .is_some_and(|version| navigation.is_still_good(version));
        let is_out_of_sight = out_of_sight.is_some();
        // Its way stays good without a mesh around it, so a mesh is there only when it needs another one.
        let wants_way = if is_out_of_sight && can_wait {
            !agent.follows_ground || (is_way_old && agent.is_way_ending(place.position))
        } else {
            is_way_old
        };
        // A mesh that comes for many whom nobody sees gives all of them their first way.
        let has_turns =
            can_wait || (is_out_of_sight && !navigation.may_get_ground_at(place.position));
        let finds_new_way = is_under_way && wants_way && (!has_turns || new_ways_left > 0);
        new_ways_left -= u32::from(finds_new_way && has_turns);
        if is_under_way && !finds_new_way && has_turns && agent.planned_mesh_version.is_none() {
            stop(agent, input, NavigationAgentStatus::Moving);
            continue;
        }
        if agent.status == NavigationAgentStatus::Unreachable && finds_new_way {
            agent.status = NavigationAgentStatus::Moving;
            agent.start_anew();
        }
        if agent.status != NavigationAgentStatus::Moving {
            continue;
        }
        let Some(mesh) = navigation.mesh() else {
            let status = if waits_for_mesh {
                NavigationAgentStatus::Moving
            } else {
                NavigationAgentStatus::Unreachable
            };
            stop(agent, input, status);
            continue;
        };
        let step = Step {
            position: place.position,
            teleport_serial: place.teleport_serial,
            arrive_distance_m: settings.arrive_distance_m,
            walks: character.is_none_or(walks_by_itself),
            is_in_the_air: character.is_some_and(is_in_the_air),
            delta_sec: time.delta_sec,
            finds_new_way,
            is_out_of_sight,
        };
        steer(agent, input, &navigation, mesh, &step);
    }
}

struct Step {
    position: WorldPosition,
    teleport_serial: u32,
    arrive_distance_m: f32,
    walks: bool,
    is_in_the_air: bool,
    delta_sec: f32,
    finds_new_way: bool,
    is_out_of_sight: bool,
}

fn stop(
    agent: &mut NavigationAgentRuntime,
    input: Option<&mut CharacterMoveInput>,
    status: NavigationAgentStatus,
) {
    agent.status = status;
    if let Some(input) = input {
        input.move_input = Vec2::ZERO;
    }
}

fn warn_if_too_large(capsule: CharacterCapsule, agent: &EntityRef) {
    const ROUNDING_M: f32 = 0.01;
    let made_for = NavigationMeshConfig::default();
    let radius_m = capsule.radius_m;
    let height_m = 2.0 * capsule.half_height_m();
    if radius_m > made_for.agent_radius_m + ROUNDING_M
        || height_m > made_for.agent_height_m + ROUNDING_M
    {
        warn!(
            "NavigationAgent {} (radius {radius_m:.2} m, height {height_m:.2} m) is larger than what the navigation \
             mesh is made for ({:.2} m, {:.2} m) and can get stuck in narrow places",
            agent.id, made_for.agent_radius_m, made_for.agent_height_m
        );
    }
}

/// A ragdoll, or a character a cutscene moves, does not walk and so is not stuck either.
fn walks_by_itself(character: &CharacterMovementRuntime) -> bool {
    use CharacterMovementState::{ExternalControl, Ragdoll, RecoveringFromRagdoll};
    !matches!(
        character.state,
        Ragdoll | RecoveringFromRagdoll | ExternalControl
    )
}

fn is_in_the_air(character: &CharacterMovementRuntime) -> bool {
    use CharacterMovementState::{Falling, Jumping};
    matches!(character.state, Jumping | Falling)
}

fn ground_offset(from: WorldPosition, to: WorldPosition) -> Vec2 {
    let offset = to.offset_from(from).as_vec3();
    Vec2::new(offset.x, offset.z)
}

/// Up to where the mesh ends for now, when the destination is not on it.
fn find_way(
    agent: &mut NavigationAgentRuntime,
    navigation: &NavigationState,
    mesh: &NavigationMesh,
    step: &Step,
) {
    let origin = navigation.origin();
    let on_mesh = |position: WorldPosition| position.offset_from(origin).as_vec3();
    let (from, to) = (on_mesh(step.position), on_mesh(agent.destination));
    let heights = if step.is_out_of_sight {
        Heights::AllAlong
    } else {
        Heights::AtCorners
    };
    agent.ends_early = navigation.may_get_ground_at(agent.destination);
    let mut way = if agent.ends_early {
        Vec::new()
    } else {
        mesh.find_way(from, to, heights)
    };
    if way.is_empty() {
        agent.ends_early |= navigation.may_have_gap_between(step.position, agent.destination);
        if agent.ends_early {
            way = mesh.find_way_toward(from, to, heights);
        }
    }
    let corners = way.iter().map(|&corner| origin.translated(corner));
    agent.corners = corners.collect();
}

fn steer(
    agent: &mut NavigationAgentRuntime,
    input: Option<&mut CharacterMoveInput>,
    navigation: &NavigationState,
    mesh: &NavigationMesh,
    step: &Step,
) {
    // No way starts in the air, so it lands first.
    if agent.planned_teleport_serial != step.teleport_serial && !step.is_in_the_air {
        agent.planned_teleport_serial = step.teleport_serial;
        agent.start_anew();
    }
    let mut is_new_corner = false;
    let mut gained_m = None;
    if step.finds_new_way || agent.planned_mesh_version.is_none() {
        agent.planned_mesh_version = Some(navigation.mesh_version());
        gained_m = agent
            .corners
            .get(agent.next_corner as usize)
            .map(|&corner| agent.progress_from_m - ground_offset(step.position, corner).length());
        let has_mesh = !navigation.may_get_ground_at(step.position);
        let has_way = (agent.next_corner as usize) < agent.corners.len();
        if has_mesh {
            find_way(agent, navigation, mesh, step);
            agent.next_corner = 1;
            if agent.corners.is_empty() {
                return stop(agent, input, NavigationAgentStatus::Unreachable);
            }
            agent.mesh_reach_m = if agent.is_way_ending(step.position) {
                (agent.mesh_reach_m * 2.0).min(MOST_OUTPOST_REACH_M)
            } else {
                OUTPOST_REACH_M
            };
            is_new_corner = true;
        } else if !(step.is_out_of_sight && has_way) {
            agent.start_anew();
            return stop(agent, input, NavigationAgentStatus::Moving);
        }
        agent.follows_ground = step.is_out_of_sight;
    }
    let offset = loop {
        let next = agent.next_corner as usize;
        let Some(&corner) = agent.corners.get(next) else {
            // The mesh comes along, and with it the rest of the way.
            let status = if agent.ends_early {
                NavigationAgentStatus::Moving
            } else {
                NavigationAgentStatus::Arrived
            };
            return stop(agent, input, status);
        };
        let is_last = next + 1 == agent.corners.len();
        let reached_m = if is_last {
            step.arrive_distance_m
        } else {
            CORNER_REACHED_M
        };
        let offset = ground_offset(step.position, corner);
        if offset.length() > reached_m {
            break offset;
        }
        if (corner.y - step.position.y).abs() > MAX_HEIGHT_OFF_PATH_M {
            // It fell off its way, or was lifted off it.
            if !step.is_in_the_air {
                agent.start_anew();
            }
            return stop(agent, input, NavigationAgentStatus::Moving);
        }
        agent.next_corner += 1;
        is_new_corner = true;
    };
    let Some(input) = input else {
        return;
    };
    let to_corner_m = offset.length();
    if let (Some(gained_m), true) = (gained_m, step.walks) {
        // The new way to the same target counts what it has gained on the old one.
        agent.progress_from_m = to_corner_m + gained_m;
    } else if is_new_corner || !step.walks {
        agent.restart_progress(to_corner_m);
    }
    if agent.is_stuck(to_corner_m, input.move_speed_mps, step.delta_sec) {
        if agent.replanned_when_stuck {
            return stop(agent, Some(input), NavigationAgentStatus::Unreachable);
        }
        agent.start_anew();
        agent.replanned_when_stuck = true;
    }
    let direction = offset.normalize();
    input.reference_yaw_rad = Radians(0.0);
    input.move_input = Vec2::new(direction.x, -direction.y);
}

/// Takes those along whom nobody can see and physics leaves alone.
pub(crate) fn walk_out_of_sight(
    steering: Steering,
    time: Res<FixedTime>,
    mut agents: Query<
        (
            EntityId,
            &NavigationAgentRuntime,
            &CharacterMoveInput,
            &mut Transform,
        ),
        With<GlobalOutOfSight>,
    >,
) {
    for (entity, agent, input, mut place) in &mut agents {
        let share = input.move_input.length().min(1.0);
        let step_m = input.move_speed_mps * share * time.delta_sec;
        let corner = agent.corners.get(agent.next_corner as usize);
        let is_walking = agent.status == NavigationAgentStatus::Moving && step_m > 0.0;
        let Some(&corner) = corner.filter(|_| is_walking && !steering.is_elsewhere(entity)) else {
            continue;
        };
        let to_corner_m = ground_offset(place.position, corner).length();
        if to_corner_m <= 0.0 {
            continue;
        }
        let offset = corner.offset_from(place.position).as_vec3();
        let share = (step_m / to_corner_m).min(1.0);
        place.edit(|place| {
            place.position = place.position.translated(offset * share);
            place.rotation = Quat::from_rotation_y(yaw_rad_of(offset));
        });
    }
}

impl NavigationAgentRuntime {
    /// Whether somebody out of sight needs a mesh around it to go on.
    pub fn waits_for_mesh(&self, position: WorldPosition) -> bool {
        self.status == NavigationAgentStatus::Moving && self.is_way_ending(position)
    }

    /// Where a mesh of its reach holds the most of the way, and some ground behind it for a way around.
    pub fn middle_of_next_way(&self, position: WorldPosition) -> WorldPosition {
        const MOST_AHEAD: f64 = 0.6;
        let way = self.destination.offset_from(position);
        let ahead_m = (way.length() / 2.0).min(self.mesh_reach_m * MOST_AHEAD);
        position.translated((way.normalize_or_zero() * ahead_m).as_vec3())
    }

    /// Early enough that a new way is there before it stops.
    fn is_way_ending(&self, position: WorldPosition) -> bool {
        const LOOK_AHEAD_M: f64 = 32.0;
        let left = self.corners.get(self.next_corner as usize..);
        let Some(left) = left.filter(|left| !left.is_empty()) else {
            return true;
        };
        if !self.ends_early {
            return false;
        }
        let from = std::iter::once(&position).chain(left);
        let steps_m = from.zip(left).map(|(from, to)| from.distance_to(*to));
        steps_m.sum::<f64>() < LOOK_AHEAD_M
    }

    /// Forgets its way, and with it that it could not get on.
    fn start_anew(&mut self) {
        self.corners.clear();
        self.planned_mesh_version = None;
        self.replanned_when_stuck = false;
    }

    fn restart_progress(&mut self, to_corner_m: f32) {
        self.progress_from_m = to_corner_m;
        self.since_progress_sec = 0.0;
    }

    /// Whether it walks but has come no nearer to its next corner for a while, as against a locked door, which the
    /// mesh knows nothing of.
    fn is_stuck(&mut self, to_corner_m: f32, move_speed_mps: f32, delta_sec: f32) -> bool {
        const STUCK_AFTER_SEC: f32 = 1.0;
        // Of what the asked speed would cover in that time.
        const LEAST_PROGRESS_FRACTION: f32 = 0.1;
        if move_speed_mps <= 0.0 {
            self.restart_progress(to_corner_m);
            return false;
        }
        let least_m = move_speed_mps * STUCK_AFTER_SEC * LEAST_PROGRESS_FRACTION;
        if self.progress_from_m - to_corner_m >= least_m {
            self.restart_progress(to_corner_m);
            self.replanned_when_stuck = false;
            return false;
        }
        self.since_progress_sec += delta_sec;
        self.since_progress_sec >= STUCK_AFTER_SEC
    }
}
