use plana_ai::navigation::components::{
    NavigationAgent, NavigationAgentRuntime, NavigationAgentStatus, NavigationMoveRequest,
    NavigationRebuildRequest, NavigationStopRequest,
};
use plana_core::logging::capture;
use plana_core::math::Vec2;
use plana_physics::character::{CharacterController, CharacterMoveInput};
use plana_physics::components::BodyMotionKind;
use plana_world::entity::EntityId;

use super::{Level, place};

const MOVE_SPEED_MPS: f32 = 4.0;

impl Level {
    fn spawn_walker(&mut self, at: [f64; 3]) -> EntityId {
        let walker = self.spawn("Walker", at);
        self.world.insert(walker, CharacterController::default());
        let input = CharacterMoveInput {
            move_speed_mps: MOVE_SPEED_MPS,
            ..CharacterMoveInput::default()
        };
        self.world.insert(walker, input);
        self.world.insert(walker, NavigationAgent::default());
        walker
    }

    fn send(&mut self, walker: EntityId, to: [f64; 3]) {
        let request = NavigationMoveRequest {
            agent: self.world.entities().make_ref(walker),
            destination: place(to),
        };
        self.world.send_request(request);
    }

    fn agent(&self, walker: EntityId) -> &NavigationAgentRuntime {
        self.world.expect(walker)
    }

    fn move_input(&self, walker: EntityId) -> Vec2 {
        self.world.expect::<CharacterMoveInput>(walker).move_input
    }

    /// A tick after which the walker goes where its input says, but not past `end_x`.
    fn walk(&mut self, walker: EntityId, end_x: f64) {
        self.tick();
        let input = self.world.expect::<CharacterMoveInput>(walker);
        let step = input.world_move_input() * (input.move_speed_mps / 60.0);
        self.edit_transform(walker, |transform| {
            transform.position = transform.position.translated(step);
            transform.position.x = transform.position.x.min(end_x);
        });
    }
}

use NavigationAgentStatus::{Arrived, Idle, Moving, Unreachable};

#[test]
fn an_agent_walks_around_a_wall_to_where_it_was_sent() {
    let mut level = Level::with_wall(3.0);
    let walker = level.spawn_walker([-3.0, 0.05, -3.0]);
    level.tick();
    level.tick();
    assert_eq!(level.agent(walker).status, Idle);

    level.send(walker, [3.0, 0.0, -3.0]);
    level.walk(walker, 6.0);
    assert_eq!(level.agent(walker).status, Moving);
    let mut farthest_z = -6.0_f64;
    for _ in 0..360 {
        level.walk(walker, 6.0);
        farthest_z = farthest_z.max(level.position(walker).z);
    }
    assert_eq!(level.agent(walker).status, Arrived);
    let end = level.position(walker);
    assert!((end.x - 3.0).abs() < 0.5 && (end.z + 3.0).abs() < 0.5);
    assert!(farthest_z > 3.0);
    assert_eq!(level.move_input(walker), Vec2::ZERO);

    level.send(walker, [-3.0, 0.0, -3.0]);
    for _ in 0..30 {
        level.walk(walker, 6.0);
    }
    assert_eq!(level.agent(walker).status, Moving);
    let agent = level.world.entities().make_ref(walker);
    level.world.send_request(NavigationStopRequest { agent });
    level.tick();
    assert_eq!(level.agent(walker).status, Idle);
    assert_eq!(level.move_input(walker), Vec2::ZERO);
}

#[test]
fn a_long_arrival_distance_does_not_cut_the_corners_on_the_way() {
    let mut level = Level::with_wall(3.0);
    let walker = level.spawn_walker([-3.0, 0.05, -3.0]);
    let agent = level.world.get_mut::<NavigationAgent>(walker).unwrap();
    agent.arrive_distance_m = 3.0;
    level.send(walker, [3.0, 0.0, -3.0]);
    let mut farthest_z = -6.0_f64;
    for _ in 0..360 {
        level.walk(walker, 6.0);
        farthest_z = farthest_z.max(level.position(walker).z);
    }
    assert_eq!(level.agent(walker).status, Arrived);
    assert!(farthest_z > 3.0);
    let end = level.position(walker);
    assert!((end.x - 3.0).hypot(end.z + 3.0) < 3.1);
}

#[test]
fn an_agent_sent_where_no_way_leads_stops_at_once_and_goes_on_once_a_way_opens() {
    let mut level = Level::with_wall(6.0);
    let walker = level.spawn_walker([-3.0, 0.05, -3.0]);
    level.tick();
    level.tick();
    level.send(walker, [3.0, 0.0, -3.0]);
    level.walk(walker, 6.0);
    level.walk(walker, 6.0);
    assert_eq!(level.agent(walker).status, Unreachable);
    assert_eq!(level.move_input(walker), Vec2::ZERO);

    let wall = level.world.find_by_name("Wall").unwrap();
    level.world.despawn(wall);
    level.tick();
    level.world.send_request(NavigationRebuildRequest {});
    for _ in 0..180 {
        level.walk(walker, 6.0);
    }
    assert_eq!(level.agent(walker).status, Arrived);
}

#[test]
fn without_a_surface_nothing_can_be_reached_and_with_one_an_agent_waits_for_the_mesh() {
    let mut level = Level::empty();
    let walker = level.spawn_walker([0.0, 0.05, 0.0]);
    level.send(walker, [3.0, 0.0, 0.0]);
    level.tick();
    assert_eq!(level.agent(walker).status, Unreachable);

    let mut level = Level::with_wall(3.0);
    let walker = level.spawn_walker([-3.0, 0.05, -3.0]);
    level.send(walker, [3.0, 0.0, -3.0]);
    level.tick();
    assert_eq!(level.agent(walker).status, Moving);
    assert_eq!(level.agent(walker).corners.len(), 0);
    level.tick();
    assert_eq!(level.agent(walker).status, Moving);
    assert_ne!(level.agent(walker).corners.len(), 0);
}

#[test]
fn an_agent_that_cannot_get_past_a_locked_door_says_so() {
    let mut level = Level::with_wall(3.0);
    // Fills the only gap. It can move, so the mesh leads through it.
    let door = level.spawn_box("Door", [0.0, 1.0, 4.5], [0.1, 1.0, 1.5]);
    level.set_motion(door, BodyMotionKind::Kinematic);
    let walker = level.spawn_walker([-3.0, 0.05, 3.0]);
    level.tick();
    level.send(walker, [3.0, 0.0, 3.0]);
    for _ in 0..60 {
        level.walk(walker, -0.4);
    }
    assert_eq!(level.agent(walker).status, Moving);
    for _ in 0..180 {
        level.walk(walker, -0.4);
    }
    assert_eq!(level.agent(walker).status, Unreachable);
    assert_eq!(level.move_input(walker), Vec2::ZERO);
}

#[test]
fn an_agent_larger_than_the_mesh_is_made_for_is_named_once() {
    let mut level = Level::with_wall(3.0);
    let walker = level.spawn_walker([-3.0, 0.05, -3.0]);
    let giant = level.spawn_walker([-3.0, 0.05, 0.0]);
    let size = (level.world).get_mut::<CharacterController>(giant).unwrap();
    size.capsule_radius_m = 0.8;
    let ((), logged) = capture(|| {
        for _ in 0..5 {
            level.send(walker, [3.0, 0.0, 3.0]);
            level.send(giant, [3.0, 0.0, 3.0]);
            level.tick();
        }
    });
    let count = |agent: EntityId| {
        let id = level.world.entities().uuid(agent).unwrap().to_string();
        (logged.iter())
            .filter(|(_, text)| text.contains(&id) && text.contains("larger than"))
            .count()
    };
    assert_eq!((count(giant), count(walker)), (1, 0));
}

#[test]
fn a_request_for_something_that_is_no_agent_is_dropped_with_a_warning() {
    let mut level = Level::empty();
    let rock = level.spawn("Rock", [0.0; 3]);
    level.send(rock, [3.0, 0.0, 0.0]);
    let ((), logged) = capture(|| level.tick());
    assert!(logged.iter().any(|(_, text)| {
        text.starts_with("NavigationMoveRequest dropped") && text.ends_with("not a NavigationAgent")
    }));
}
