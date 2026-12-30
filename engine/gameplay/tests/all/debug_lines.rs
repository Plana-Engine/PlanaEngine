use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_gameplay::player_spawn::PlayerStart;
use plana_physics::components::Collider;
use plana_world::components::Transform;
use plana_world::debug_draw::{DebugDraw, DebugDrawParams, DebugLine, DebugMesh};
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
fn drawn_from(session: &mut Session, view: WorldPosition) -> (Vec<DebugLine>, Option<DebugMesh>) {
    let lines = session.world.service_mut::<DebugDraw>().unwrap();
    lines.clear();
    lines.view_origin = view;
    session
        .systems
        .run_stage(SystemStage::Extract, &mut session.world)
        .unwrap();
    let lines = session.world.service::<DebugDraw>().unwrap();
    (lines.lines().to_vec(), lines.meshes().first().copied())
}

#[test]
fn a_player_start_shows_the_capsule_and_the_way_of_a_character_until_play_begins() {
    let mut session = start_at(Transform {
        rotation: Quat::from_axis_angle(Vec3::Y, 90.0_f32.to_radians()),
        ..Transform::at(10.0, 2.0, 0.0)
    });
    let far = WorldPosition::default();
    let shows_nothing = |session: &mut Session| {
        let (lines, arrow) = drawn_from(session, far);
        lines.is_empty() && arrow.is_none()
    };
    assert!(shows_nothing(&mut session));

    show(&mut session);
    let (lines, arrow) = drawn_from(&mut session, far);
    let points = || lines.iter().flat_map(|line| [line.start, line.end]);
    let top = points().map(|point| point.y).fold(f64::MIN, f64::max);
    assert!((top - 3.8).abs() < 1e-3, "{top}");
    let arrow = arrow.unwrap();
    assert!((arrow.rotation * Vec3::NEG_Z - Vec3::NEG_X).length() < 1e-3);
    assert!((arrow.position.y - 2.03).abs() < 1e-3);

    session.tick();
    assert!(shows_nothing(&mut session));
}

#[test]
fn the_arrow_of_a_player_start_lies_on_the_floor_also_on_a_slope_or_a_little_off() {
    for (slope_deg, start_height_m) in [(0.0, 0.0), (0.0, 0.3), (0.0, -0.3), (30.0, 0.0)] {
        let mut session = start_at(Transform::at(0.0, start_height_m, 0.0));
        let slope = Quat::from_axis_angle(Vec3::X, f32::to_radians(slope_deg));
        let up = slope * Vec3::Y;
        let floor = session.world.spawn("Floor");
        let place = Transform {
            position: WorldPosition::default().translated(up * -0.5),
            rotation: slope,
            ..Transform::default()
        };
        session.world.insert(floor, place);
        let collider = Collider {
            half_extents_m: Vec3::new(5.0, 0.5, 5.0),
            ..Collider::default()
        };
        session.world.insert(floor, collider);
        (session.systems)
            .run_stage(SystemStage::Physics, &mut session.world)
            .unwrap();
        show(&mut session);
        let (_, arrow) = drawn_from(&mut session, WorldPosition::new(9.0, 9.0, 9.0));
        let arrow = arrow.unwrap();
        let above_floor = |along: f32| {
            let point = arrow
                .position
                .translated(arrow.rotation * Vec3::NEG_Z * along);
            point
                .offset_from(WorldPosition::default())
                .as_vec3()
                .dot(up)
        };
        for along in [0.0, arrow.scale] {
            let above_m = above_floor(along);
            assert!(
                (above_m - 0.03).abs() < 1e-3,
                "{slope_deg} {start_height_m} {above_m}"
            );
        }
    }
}

#[test]
fn a_player_start_shows_no_lines_to_a_view_inside_or_beside_it() {
    let mut session = start_at(Transform::default());
    show(&mut session);
    let mut count_from = |z| {
        drawn_from(&mut session, WorldPosition::new(0.0, 1.6, z))
            .0
            .len()
    };
    assert_eq!(count_from(0.0), 0);
    assert_eq!(count_from(1.0), 0);
    assert!(count_from(3.0) > 0);
}
