//! Where a frame between two ticks is drawn from.

use plana_core::angle::Degrees;
use plana_core::json_object;
use plana_core::math::{Vec2, Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg};
use plana_gameplay::camera_rig::{ThirdPersonCamera, ThirdPersonCameraRuntime};
use plana_gameplay::camera_shake::CameraShake;
use plana_platform::input::InputFrame;
use plana_runtime::config::HeadlessClock;
use plana_world::components::{Camera, FollowLag, Projection, ProjectionKind, Transform};
use plana_world::draw_pose::DrawnCamera;
use plana_world::entity::EntityId;

use crate::arena::Play;

const FRAME_SEC: f64 = 1.0 / 144.0;

fn play(frame_sec: f64) -> Play {
    Play::with(|config| {
        config.headless_clock = HeadlessClock::FrameSec(frame_sec);
    })
}

impl Play {
    fn camera(&mut self, name: &str, position: WorldPosition, camera: Camera) -> EntityId {
        let entity = self.world.spawn(name);
        let place = Transform {
            position,
            ..Transform::default()
        };
        self.world.insert(entity, place);
        self.world.insert(entity, camera);
        entity
    }
    fn drawn(&self) -> &DrawnCamera {
        self.world.resource().unwrap()
    }
}

const FROM: WorldPosition = WorldPosition::new(0.0, 1.5, 4.0);
const TO: WorldPosition = WorldPosition::new(10.0, 1.5, 4.0);

/// The first camera is drawn; the second one takes over once it `is_active`.
fn two_cameras(blend_in_sec: f32) -> (Play, EntityId) {
    let mut play = play(1.0 / 60.0);
    let first = play.camera("From", FROM, Camera::default());
    let second = Camera {
        is_active: false,
        order: 1,
        blend_in_sec,
        ..Camera::default()
    };
    let second = play.camera("To", TO, second);
    for (camera, fov_y_deg) in [(first, 50.0), (second, 90.0)] {
        let projection = Projection {
            fov_y_deg: Degrees(fov_y_deg),
            ..Projection::default()
        };
        play.world.insert(camera, projection);
    }
    play.frames(3);
    assert_eq!(play.drawn().entity, Some(first));
    (play, second)
}
fn activate(play: &mut Play, camera: EntityId) {
    let camera = play.world.get_mut::<Camera>(camera).unwrap();
    camera.is_active = true;
}

#[test]
fn a_camera_with_blend_in_eases_the_view_in() {
    let (mut play, second) = two_cameras(0.5);
    let cuts = play.drawn().view_cut_serial;
    activate(&mut play, second);
    let mut views = Vec::new();
    for _ in 0..32 {
        play.frames(1);
        let drawn = play.drawn();
        assert_eq!(drawn.view_cut_serial, cuts);
        views.push((drawn.pose.position.x, drawn.projection.fov_y_deg.0));
    }
    assert!(views[0].0 < 1.0);
    assert!(
        views
            .windows(2)
            .all(|pair| pair[0].0 <= pair[1].0 && pair[0].1 <= pair[1].1)
    );
    assert!((3.0..7.0).contains(&views[15].0), "{}", views[15].0);
    assert!((60.0..80.0).contains(&views[15].1), "{}", views[15].1);
    assert_eq!(views[31], (TO.x, 90.0));
}

#[test]
fn a_camera_without_blend_in_cuts() {
    let (mut play, second) = two_cameras(0.0);
    let cuts = play.drawn().view_cut_serial;
    activate(&mut play, second);
    play.frames(1);
    assert_eq!(play.drawn().pose.position, TO);
    assert_eq!(play.drawn().view_cut_serial, cuts + 1);
}

#[test]
fn a_blend_and_a_shake_hold_while_the_simulation_is_paused() {
    let (mut play, second) = two_cameras(0.5);
    activate(&mut play, second);
    play.frames(10);
    play.set_paused(true);
    play.frames(1);
    let held = play.drawn().pose.position;
    assert!(held.x > FROM.x && held.x < TO.x);
    play.frames(20);
    assert_eq!(play.drawn().pose.position, held);
    play.set_paused(false);
    play.frames(40);
    assert_eq!(play.drawn().pose.position, TO);

    play.world.insert(second, CameraShake::default());
    play.world
        .send_request_json("CameraShakeRequest", &json_object! {})
        .unwrap();
    play.frames(5);
    play.set_paused(true);
    play.frames(2);
    let held = play.drawn().pose.position;
    assert_ne!(held, TO);
    play.frames(20);
    assert_eq!(play.drawn().pose.position, held);
}

#[test]
fn a_shake_moves_only_the_drawn_view_and_fades_out() {
    let mut play = play(1.0 / 60.0);
    let camera = play.camera("Camera", FROM, Camera::default());
    play.world.insert(camera, CameraShake::default());
    let largest_offset_m = |play: &mut Play, frames: u32| {
        let mut largest: f64 = 0.0;
        for _ in 0..frames {
            play.frames(1);
            largest = largest.max(play.drawn().pose.position.distance_to(FROM));
        }
        largest
    };
    let shake = |play: &mut Play, strength: f64| {
        let request = json_object! { "StrengthFraction": strength };
        play.send_recorded_request("CameraShakeRequest", &request)
            .unwrap();
    };
    assert_eq!(largest_offset_m(&mut play, 3), 0.0);

    shake(&mut play, 1.0);
    let strong = largest_offset_m(&mut play, 12);
    assert!(strong > 0.02 && strong < 0.08 * 1.5, "{strong}");
    assert_eq!(play.world.expect::<Transform>(camera).position, FROM);
    // The default shake ends after 0.6 s.
    play.frames(40);
    assert_eq!(largest_offset_m(&mut play, 10), 0.0);

    shake(&mut play, 0.3);
    let weak = largest_offset_m(&mut play, 12);
    assert!(weak > 0.0 && weak < strong * 0.5, "{weak}");
}

#[test]
fn the_drawn_camera_has_the_projection_of_the_active_one() {
    let mut play = play(1.0 / 60.0);
    let camera = play.camera("Top", FROM, Camera::default());
    let projection = Projection {
        kind: ProjectionKind::Orthographic,
        orthographic_height_m: 24.0,
        ..Projection::default()
    };
    play.world.insert(camera, projection);
    play.frames(1);
    let drawn = &play.drawn().projection;
    assert_eq!(drawn.kind, ProjectionKind::Orthographic);
    assert_eq!(drawn.orthographic_height_m, 24.0);
}

/// A camera behind the hero of the player of this machine.
fn behind_the_hero(lags: bool) -> (Play, EntityId) {
    let mut play = play(FRAME_SEC);
    play.set_tuning_stagger(0.0);
    let camera = play.camera("Orbit", WorldPosition::default(), Camera::default());
    play.world.insert(camera, ThirdPersonCamera::default());
    if lags {
        play.world.insert(camera, FollowLag::default());
    }
    (play, camera)
}

impl Play {
    fn set_tuning_stagger(&mut self, stagger_mps: f64) {
        let patch = json_object! { "StaggerMps": stagger_mps };
        self.patch_tuning("hero", &patch).unwrap();
    }
}

#[test]
fn a_spring_arm_view_moves_evenly_with_the_drawn_character() {
    for (lags, frames_until_steady) in [(false, 10), (true, 480)] {
        let (mut play, _) = behind_the_hero(lags);
        for _ in 0..frames_until_steady {
            play.input(1.0, 0.0);
            play.frames(1);
        }
        let mut before_x = play.drawn().pose.position.x;
        for frame in 0..30 {
            play.input(1.0, 0.0);
            play.frames(1);
            let x = play.drawn().pose.position.x;
            let moved_m = x - before_x;
            assert!(
                (moved_m - 3.0 * FRAME_SEC).abs() < 1e-6,
                "lags {lags}, frame {frame}: moved {moved_m} m"
            );
            before_x = x;
        }
    }
}

#[test]
fn mouse_movement_turns_the_drawn_view_before_a_tick_takes_it() {
    const MOUSE_STEP: f32 = 1.5;
    let (mut play, camera) = behind_the_hero(false);
    play.frames(20);
    let mut pending = 0.0;
    let mut frames_without_tick = 0;
    for frame in 0..24 {
        let tick = play.tick();
        play.platform().inject_input(InputFrame {
            look_delta: Vec2::new(MOUSE_STEP, 0.0),
            injected: true,
            ..InputFrame::default()
        });
        play.frames(1);
        if play.tick() == tick {
            pending += MOUSE_STEP;
            frames_without_tick += 1;
        } else {
            pending = 0.0;
        }
        let run: &ThirdPersonCameraRuntime = play.world.expect(camera);
        let yaw_deg = run.orbit_yaw_deg.0 - pending * 0.22;
        let turned = quat_from_pitch_yaw_roll_deg(Vec3::new(run.orbit_pitch_deg.0, yaw_deg, 0.0));
        let forward = play.drawn().pose.rotation * Vec3::FORWARD;
        let away = (forward - turned * Vec3::FORWARD).length();
        assert!(away < 1e-4, "frame {frame}: {away}");
    }
    assert!(frames_without_tick > 8);
}
