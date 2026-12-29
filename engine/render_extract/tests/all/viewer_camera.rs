use std::f32::consts::FRAC_PI_2;

use plana_core::input::{InputFrame, KeyCode, Keys};
use plana_core::math::{Quat, Vec2, Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg};
use plana_render_extract::{FlightInput, FlightKeys, ViewerCamera};
use plana_world::components::{ProjectionKind, Transform};
use plana_world::input::actions::InputBindingsParams;

use crate::is_near;

const TICK_SEC: f64 = 1.0 / 60.0;
const START: WorldPosition = WorldPosition::new(0.0, 2.0, 5.0);

fn viewer() -> ViewerCamera {
    let mut viewer = ViewerCamera::default();
    viewer.stand_at(START, Quat::IDENTITY);
    viewer
}
fn pose(viewer: &ViewerCamera) -> &Transform {
    viewer.pose.as_ref().unwrap()
}
fn is_at(viewer: &ViewerCamera, place: WorldPosition) -> bool {
    pose(viewer).position.distance_to(place) < 1.0e-5
}

fn read(held: &[KeyCode], look_delta: Vec2, keys: FlightKeys) -> FlightInput {
    let mut frame = InputFrame {
        look_delta,
        keys: Keys::default(),
        ..InputFrame::default()
    };
    for &key in held {
        frame.keys.down.insert(key);
    }
    FlightInput::read(&InputBindingsParams::default(), &frame, keys)
}
fn flown_up_m(viewer: &mut ViewerCamera) -> f64 {
    let climbs = [KeyCode::MouseRight, KeyCode::KeyE];
    let input = read(&climbs, Vec2::ZERO, FlightKeys::WhileLooking);
    let before_y = pose(viewer).position.y;
    viewer.fly(&input, TICK_SEC);
    pose(viewer).position.y - before_y
}

#[test]
fn the_button_that_turns_the_view_decides_what_the_keys_do() {
    let mouse = Vec2::new(10.0, 0.0);
    let ignored = [KeyCode::KeyW, KeyCode::KeyE];
    assert!(read(&ignored, mouse, FlightKeys::WhileLooking).is_idle());

    let mut place = Transform::default();
    let controls = ViewerCamera::default().controls;
    let steers = read(&ignored, mouse, FlightKeys::Always);
    steers.fly(&mut place, &controls, TICK_SEC);
    let step_m = f64::from(controls.move_speed_mps) * TICK_SEC;
    assert!((place.position.z + step_m).abs() < 1.0e-6);
    assert_eq!((place.position.y, place.rotation), (0.0, Quat::IDENTITY));

    let turns = read(&[KeyCode::MouseRight], mouse, FlightKeys::Always);
    turns.fly(&mut place, &controls, TICK_SEC);
    let forward = place.rotation * Vec3::NEG_Z;
    assert!(is_near(
        forward.x,
        (10.0 * controls.look_turn_per_pixel_rad).sin()
    ));
    let sinks = [KeyCode::MouseRight, KeyCode::KeyQ];
    read(&sinks, Vec2::ZERO, FlightKeys::Always).fly(&mut place, &controls, TICK_SEC);
    assert!((place.position.y + step_m).abs() < 1.0e-6);
    // Looking up ends just before the zenith.
    let up = read(
        &[KeyCode::MouseRight],
        Vec2::new(0.0, -1.0e5),
        FlightKeys::Always,
    );
    up.fly(&mut place, &controls, TICK_SEC);
    let pitch_rad = (place.rotation * Vec3::NEG_Z).y.asin();
    assert!((1.5..FRAC_PI_2 - 0.01).contains(&pitch_rad), "{pitch_rad}");
}

#[test]
fn a_camera_that_was_never_drawn_does_not_fly() {
    let mut viewer = ViewerCamera::default();
    let input = read(&[KeyCode::KeyW], Vec2::ZERO, FlightKeys::Always);
    viewer.fly(&input, TICK_SEC);
    assert_eq!(viewer.pose.map(|pose| pose.position), None);
}

#[test]
fn focus_backs_off_until_the_sphere_fits_the_view() {
    let mut viewer = viewer();
    let center = WorldPosition::new(10.0, 1.0, -5.0);
    let cuts = viewer.cut_serial;
    viewer.focus(center, 2.0, 1.0);
    assert_ne!(viewer.cut_serial, cuts);
    let half_view_rad = 0.5 * viewer.lens.fov_y_deg.0.to_radians();
    let distance_m = f64::from(2.0 / half_view_rad.sin());
    assert!((pose(&viewer).position.distance_to(center) - distance_m).abs() < 1.0e-3);
    let to_center = center
        .offset_from(pose(&viewer).position)
        .as_vec3()
        .normalize();
    assert!(is_near(
        (pose(&viewer).rotation * Vec3::NEG_Z).dot(to_center),
        1.0
    ));
    // A narrow view needs more distance.
    viewer.focus(center, 2.0, 0.5);
    assert!(pose(&viewer).position.distance_to(center) > distance_m * 1.5);

    // From above a thing, a view that looks up does not back off through the floor.
    let looks_up = quat_from_pitch_yaw_roll_deg(Vec3::new(10.0, 0.0, 0.0));
    viewer.stand_at(center.translated(Vec3::new(0.0, 3.0, 8.0)), looks_up);
    viewer.focus(center, 2.0, 1.0);
    assert!(pose(&viewer).position.y > center.y);

    viewer.focus(center, 1000.0, 1.0);
    let distance_m = pose(&viewer).position.distance_to(center);
    assert!(f64::from(viewer.lens.far_plane_m) > distance_m + 1000.0);
}

#[test]
fn the_mouse_zooms_pans_and_changes_the_speed() {
    let mut viewer = viewer();
    viewer.zoom(2.0);
    assert!(pose(&viewer).position.z < START.z - 0.5);
    viewer.zoom(-2.0);
    assert!(is_at(&viewer, START));

    // The camera follows the mouse: right, and up for a mouse that moves up.
    viewer.pan(Vec2::new(100.0, -50.0), 720.0);
    let panned_m = pose(&viewer).position.x;
    assert!(panned_m > 0.1);
    let expected = WorldPosition::new(panned_m, START.y + 0.5 * panned_m, START.z);
    assert!(is_at(&viewer, expected));

    let flown_m = flown_up_m(&mut viewer);
    assert!(flown_m > 1.0e-4);
    for (wheel_steps, factor) in [(2.0, 1.44), (-1000.0, 0.1), (1000.0, 10.0)] {
        viewer.change_speed(wheel_steps);
        let scaled_m = flown_up_m(&mut viewer);
        assert!(
            (scaled_m / flown_m - factor).abs() < 1.0e-2 * factor,
            "{scaled_m}"
        );
    }
}

#[test]
fn a_pivot_stays_where_it_is_seen_while_the_view_orbits_it() {
    let mut viewer = viewer();
    let pivot = WorldPosition::new(1.0, 1.0, 0.0);
    let seen = |viewer: &ViewerCamera| {
        let pose = pose(viewer);
        pose.rotation.inverse() * pivot.offset_from(pose.position).as_vec3()
    };
    let before = seen(&viewer);
    viewer.orbit(pivot, Vec2::new(300.0, 120.0));
    assert!((seen(&viewer) - before).length() < 1.0e-4);
    // Dragging right and down shows the pivot's left side and top.
    let position = pose(&viewer).position;
    assert!(position.x < 0.0 && position.y > START.y);
}

#[test]
fn a_view_along_an_axis_has_no_perspective_until_it_is_turned() {
    let mut viewer = viewer();
    let pivot = WorldPosition::new(1.0, 0.0, -2.0);
    viewer.stand_at(WorldPosition::new(1.0, 0.0, 8.0), Quat::IDENTITY);
    viewer.look_along(Vec3::NEG_Y, pivot, 0.0);
    assert_eq!(viewer.lens.kind, ProjectionKind::Orthographic);
    let rotation = pose(&viewer).rotation;
    assert!((rotation * Vec3::NEG_Z + Vec3::Y).length() < 1.0e-5);
    assert!((rotation * Vec3::Y - Vec3::NEG_Z).length() < 1.0e-5);
    // As much as was seen from 10 m away.
    let height_m = viewer.lens.orthographic_height_m;
    let expected_m = 20.0 * (0.5 * viewer.lens.fov_y_deg.0.to_radians()).tan();
    assert!(is_near(height_m, expected_m));
    viewer.zoom(1.0);
    assert!(viewer.lens.orthographic_height_m < height_m);
    viewer.zoom(-1.0);
    assert!(is_near(viewer.lens.orthographic_height_m, height_m));

    viewer.orbit(pivot, Vec2::ZERO);
    assert_eq!(viewer.lens.kind, ProjectionKind::Orthographic);
    viewer.look_in_perspective();
    assert_eq!(viewer.lens.kind, ProjectionKind::Perspective);
    assert!((pose(&viewer).position.distance_to(pivot) - 10.0).abs() < 1.0e-2);
}

#[test]
fn a_view_along_an_axis_shows_the_whole_of_what_it_looks_at() {
    const RADIUS_M: f32 = 200.0;
    let center = WorldPosition::new(0.0, 0.0, 0.0);
    let seen_from = |viewer: &ViewerCamera| {
        let distance_m = pose(viewer).position.distance_to(center) as f32;
        assert!(viewer.lens.far_plane_m - distance_m >= RADIUS_M);
        distance_m - viewer.lens.near_plane_m
    };
    let mut viewer = viewer();
    viewer.look_along(Vec3::NEG_Z, center, RADIUS_M);
    assert!(seen_from(&viewer) >= RADIUS_M);
    viewer.look_along(Vec3::NEG_Z, center, 0.0);
    viewer.focus(center, RADIUS_M, 1.0);
    assert!(viewer.lens.orthographic_height_m >= 2.0 * RADIUS_M);
    assert!(seen_from(&viewer) >= RADIUS_M);
    // A closer look at a detail cuts nothing away, and a wider one shows what is around as well.
    viewer.zoom(20.0);
    assert!(seen_from(&viewer) >= RADIUS_M);
    viewer.zoom(-30.0);
    assert!(seen_from(&viewer) >= 0.5 * viewer.lens.orthographic_height_m);
}
