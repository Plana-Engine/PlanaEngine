use plana_core::json_object;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_gameplay::kinematic_mover::{KinematicMover, MoverMoveRequest, MoverReachedMessage};
use plana_world::components::Transform;
use plana_world::entity::EntityId;

use crate::{EmptyGame, Session};

struct Door {
    session: Session,
    entity: EntityId,
    reached: usize,
}

impl Door {
    fn new() -> Self {
        let mut session = Session::new(&EmptyGame);
        let door = session.world.spawn("Door");
        let position = WorldPosition::new(1.0, 0.0, 0.0);
        session.world.insert(
            door,
            Transform {
                position,
                ..Transform::default()
            },
        );
        session.world.insert(
            door,
            KinematicMover {
                move_duration_sec: 10.0 / 60.0,
            },
        );
        Self {
            session,
            entity: door,
            reached: 0,
        }
    }

    fn ticks(&mut self, count: u32) {
        for _ in 0..count {
            self.session.tick();
            for message in self.session.world.messages::<MoverReachedMessage>() {
                let entities = self.session.world.entities();
                assert_eq!(entities.resolve(&message.mover), Some(self.entity));
                self.reached += 1;
            }
        }
    }

    fn ask(&mut self, offset_m: Vec3, rotation_offset: Quat) {
        let mover = self.session.world.entities().make_ref(self.entity);
        self.session.world.send_request(MoverMoveRequest {
            mover,
            offset_m,
            rotation_offset,
        });
    }

    fn snap(&mut self) {
        let mover = KinematicMover {
            move_duration_sec: 0.0,
        };
        self.session.world.insert(self.entity, mover);
    }

    #[track_caller]
    fn stands_at(&self, x: f64, y: f64, z: f64, margin: f64) {
        let position = self.place().position;
        let away = position.distance_to(WorldPosition::new(x, y, z));
        assert!(away <= margin, "{position:?} is {away} m away");
    }
    fn place(&self) -> &Transform {
        self.session.world.expect(self.entity)
    }
}

const UP: Vec3 = Vec3::new(0.0, 2.0, 0.0);
const FORWARD: Vec3 = Vec3::new(0.0, 0.0, -4.0);
const HOME: Vec3 = Vec3::ZERO;

#[test]
fn it_moves_to_an_offset_from_its_rest_and_back_and_says_when_it_arrives() {
    let mut run = Door::new();
    run.ticks(2);
    run.stands_at(1.0, 0.0, 0.0, 1e-9);

    let open = Quat::from_axis_angle(Vec3::Y, 90_f32.to_radians());
    run.ask(UP, open);
    run.ticks(5);
    run.stands_at(1.0, 1.0, 0.0, 0.01);
    assert_eq!(run.reached, 0);
    run.ticks(10);
    run.stands_at(1.0, 2.0, 0.0, 1e-6);
    assert!((run.place().rotation.dot(open).abs() - 1.0).abs() < 1e-5);
    assert_eq!(run.reached, 1);

    let uuid = run.session.world.entities().uuid(run.entity).unwrap();
    let home = json_object! {"mover": uuid.to_string()};
    run.session
        .world
        .send_request_json("MoverMoveRequest", &home)
        .unwrap();
    run.ticks(15);
    run.stands_at(1.0, 0.0, 0.0, 1e-6);
    assert!((run.place().rotation.w.abs() - 1.0).abs() < 1e-5);
    assert_eq!(run.reached, 2);
}

#[test]
fn a_move_asked_for_in_a_pause_waits_for_the_game_to_go_on() {
    let mut run = Door::new();
    run.ticks(1);
    run.snap();
    run.session.paused_by_tools = true;
    run.ask(FORWARD, Quat::default());
    run.ticks(3);
    run.stands_at(1.0, 0.0, 0.0, 1e-9);
    run.session.paused_by_tools = false;
    run.ticks(1);
    run.stands_at(1.0, 0.0, -4.0, 1e-9);
    assert_eq!(run.reached, 1);
}

#[test]
fn a_new_move_starts_where_the_mover_is_and_one_for_another_entity_is_dropped() {
    let mut run = Door::new();
    run.ticks(1);
    run.ask(FORWARD, Quat::default());
    run.ticks(5);
    run.stands_at(1.0, 0.0, -2.0, 0.01);

    run.ask(HOME, Quat::default());
    let wall = run.session.world.spawn("Wall");
    run.session.world.insert(wall, Transform::default());
    let mover = run.session.world.entities().make_ref(wall);
    run.session.world.send_request(MoverMoveRequest {
        mover,
        offset_m: UP,
        ..MoverMoveRequest::default()
    });
    run.ticks(1);
    run.stands_at(1.0, 0.0, -1.8, 0.01);
    let wall_at = run.session.world.expect::<Transform>(wall).position;
    assert_eq!(wall_at, WorldPosition::default());
    run.ticks(10);
    run.stands_at(1.0, 0.0, 0.0, 1e-6);
    assert_eq!(run.reached, 1);
}

#[test]
fn placed_elsewhere_it_moves_from_its_new_place() {
    let mut run = Door::new();
    run.ticks(1);
    run.snap();
    run.ask(UP, Quat::default());
    run.ticks(1);
    let position = run.place().position.translated(Vec3::new(5.0, 0.0, 0.0));
    let place = Transform {
        position,
        ..Transform::default()
    };
    run.session.world.insert(run.entity, place);
    run.ask(HOME, Quat::default());
    run.ticks(1);
    run.stands_at(6.0, 0.0, 0.0, 1e-6);
}

#[test]
fn asked_for_the_same_move_every_tick_it_arrives_as_soon() {
    let mut run = Door::new();
    run.ticks(1);
    for _ in 0..10 {
        run.ask(UP, Quat::IDENTITY);
        run.ticks(1);
    }
    run.stands_at(1.0, 2.0, 0.0, 1e-6);
    assert_eq!(run.reached, 1);
}
