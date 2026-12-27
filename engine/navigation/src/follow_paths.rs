//! Walks agents along their paths: it sets the move input of their characters.

use log::warn;
use plana_core::angle::Radians;
use plana_core::math::{Vec2, WorldPosition};
use plana_physics::character::{
    CharacterController, CharacterControllerRuntime, CharacterMoveInput, CharacterMovementState,
};
use plana_world::components::GlobalTransform;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::{Query, With};
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::{Res, Steering, Taker};

use crate::components::{
    NavigationAgent, NavigationAgentRuntime, NavigationAgentStatus, NavigationMoveRequest,
    NavigationStopRequest, NavigationSurface,
};
use crate::navigation_mesh::{NavigationMesh, NavigationMeshConfig};
use crate::navigation_state::NavigationState;

/// Corners stand off the walls by the agent's radius, so turning this early keeps it off them.
const CORNER_REACHED_M: f32 = 0.3;

type Agents<'w> = Query<
    'w,
    (
        EntityId,
        &'static NavigationAgent,
        &'static mut NavigationAgentRuntime,
        &'static GlobalTransform,
        Option<&'static mut CharacterMoveInput>,
        Option<&'static CharacterControllerRuntime>,
    ),
>;

pub(crate) fn follow_paths(
    entities: &Entities,
    steering: Steering,
    navigation: Res<NavigationState>,
    time: Res<FixedTime>,
    surfaces: Query<(), With<NavigationSurface>>,
    characters: Query<&CharacterController>,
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
        let Some((entity, _, agent, ..)) = agent.and_then(|agent| agents.get_mut(agent)) else {
            continue;
        };
        agent.status = NavigationAgentStatus::Moving;
        agent.destination = request.destination;
        agent.corners.clear();
        agent.planned_mesh_version = None;
        agent.replanned_when_stuck = false;
        if !std::mem::replace(&mut agent.checked_size, true)
            && let Some(character) = characters.get(entity)
        {
            warn_if_too_large(character, &request.agent);
        }
    }
    for request in stops.take() {
        let agent = find_agent(&agents, &request.agent, "NavigationStopRequest");
        if let Some((_, _, agent, _, input, _)) = agent.and_then(|agent| agents.get_mut(agent)) {
            agent.corners.clear();
            stop(agent, input, NavigationAgentStatus::Idle);
        }
    }

    let waits_for_first_build = !surfaces.is_empty() && !navigation.is_built();
    for (entity, settings, agent, place, input, character) in &mut agents {
        if steering.is_elsewhere(entity) {
            continue;
        }
        if agent.status == NavigationAgentStatus::Unreachable
            && agent.planned_mesh_version != Some(navigation.mesh_version())
        {
            agent.status = NavigationAgentStatus::Moving;
            agent.replanned_when_stuck = false;
        }
        if agent.status != NavigationAgentStatus::Moving {
            continue;
        }
        let Some(mesh) = navigation.mesh() else {
            let status = if waits_for_first_build {
                NavigationAgentStatus::Moving
            } else {
                NavigationAgentStatus::Unreachable
            };
            stop(agent, input, status);
            continue;
        };
        let step = Step {
            position: place.position,
            arrive_distance_m: settings.arrive_distance_m,
            walks: character.is_none_or(walks_by_itself),
            delta_sec: time.delta_sec,
        };
        steer(agent, input, &navigation, mesh, &step);
    }
}

struct Step {
    position: WorldPosition,
    arrive_distance_m: f32,
    walks: bool,
    delta_sec: f32,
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

fn warn_if_too_large(character: &CharacterController, agent: &EntityRef) {
    const ROUNDING_M: f32 = 0.01;
    let made_for = NavigationMeshConfig::default();
    let radius_m = character.capsule_radius_m;
    let height_m = 2.0 * (character.standing_cylinder_half_height_m + radius_m);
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
fn walks_by_itself(character: &CharacterControllerRuntime) -> bool {
    use CharacterMovementState::{ExternalControl, Ragdoll, RecoveringFromRagdoll};
    !matches!(
        character.state,
        Ragdoll | RecoveringFromRagdoll | ExternalControl
    )
}

fn ground_offset(from: WorldPosition, to: WorldPosition) -> Vec2 {
    let offset = to.offset_from(from).as_vec3();
    Vec2::new(offset.x, offset.z)
}

fn steer(
    agent: &mut NavigationAgentRuntime,
    input: Option<&mut CharacterMoveInput>,
    navigation: &NavigationState,
    mesh: &NavigationMesh,
    step: &Step,
) {
    let mut is_new_corner = false;
    if agent.planned_mesh_version != Some(navigation.mesh_version()) {
        agent.planned_mesh_version = Some(navigation.mesh_version());
        let origin = navigation.origin();
        let on_mesh = |position: WorldPosition| position.offset_from(origin).as_vec3();
        let path = mesh.find_path(on_mesh(step.position), on_mesh(agent.destination));
        agent.corners = path
            .iter()
            .map(|&corner| origin.translated(corner))
            .collect();
        agent.next_corner = 1;
        if agent.corners.is_empty() {
            return stop(agent, input, NavigationAgentStatus::Unreachable);
        }
        is_new_corner = true;
    }
    let offset = loop {
        let next = agent.next_corner as usize;
        let Some(&corner) = agent.corners.get(next) else {
            return stop(agent, input, NavigationAgentStatus::Arrived);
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
        agent.next_corner += 1;
        is_new_corner = true;
    };
    let Some(input) = input else {
        return;
    };
    let to_corner_m = offset.length();
    if is_new_corner || !step.walks {
        agent.restart_progress(to_corner_m);
    }
    if agent.is_stuck(to_corner_m, input.move_speed_mps, step.delta_sec) {
        if agent.replanned_when_stuck {
            return stop(agent, Some(input), NavigationAgentStatus::Unreachable);
        }
        agent.replanned_when_stuck = true;
        agent.planned_mesh_version = None;
    }
    let direction = offset.normalize();
    input.reference_yaw_rad = Radians(0.0);
    input.move_input = Vec2::new(direction.x, -direction.y);
}

impl NavigationAgentRuntime {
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
