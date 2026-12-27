use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_gameplay::player_spawn::PlayerStart;
use plana_world::components::Transform;
use plana_world::debug_draw::{DebugDraw, DebugDrawParams, DebugLine};
use plana_world::system::SystemStage;

use crate::{EmptyGame, Session};

fn start_at(place: Transform) -> Session {
    let mut session = Session::new(&EmptyGame);
    let start = session.world.spawn("Start");
    session.world.insert(start, place);
    session.world.insert(start, PlayerStart {});
    session
}
fn show(session: &mut Session) {
    let params = session.world.resource_mut::<DebugDrawParams>().unwrap();
    params.player_starts = true;
}
fn drawn_from(session: &mut Session, view: WorldPosition) -> Vec<DebugLine> {
    let lines = session.world.service_mut::<DebugDraw>().unwrap();
    lines.clear();
    lines.view_origin = view;
    session
        .systems
        .run_stage(SystemStage::Extract, &mut session.world)
        .unwrap();
    let lines = session.world.service::<DebugDraw>().unwrap();
    lines.lines().to_vec()
}

#[test]
fn a_player_start_shows_the_capsule_and_the_way_of_a_character_until_play_begins() {
    let mut session = start_at(Transform {
        rotation: Quat::from_axis_angle(Vec3::UP, 90.0_f32.to_radians()),
        ..Transform::at(10.0, 2.0, 0.0)
    });
    let far = WorldPosition::default();
    assert!(drawn_from(&mut session, far).is_empty());

    show(&mut session);
    let lines = drawn_from(&mut session, far);
    let points = || lines.iter().flat_map(|line| [line.start, line.end]);
    let top = points().map(|point| point.y).fold(f64::MIN, f64::max);
    let front = points().map(|point| point.x).fold(f64::MAX, f64::min);
    assert!((top - 3.8).abs() < 1e-3, "{top}");
    assert!((front - 9.0).abs() < 1e-3, "{front}");

    session.tick();
    assert!(drawn_from(&mut session, far).is_empty());
}

#[test]
fn a_player_start_shows_no_lines_to_a_view_inside_or_beside_it() {
    let mut session = start_at(Transform::default());
    show(&mut session);
    let mut count_from = |z| drawn_from(&mut session, WorldPosition::new(0.0, 1.6, z)).len();
    assert_eq!(count_from(0.0), 0);
    assert_eq!(count_from(1.0), 0);
    assert!(count_from(3.0) > 0);
}
