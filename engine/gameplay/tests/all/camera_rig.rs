use plana_core::angle::Degrees;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Quat, Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg};
use plana_gameplay::camera_rig::{
    CameraAimRequest, FirstPersonCamera, FirstPersonCameraRuntime, FixedAngleCamera,
    ThirdPersonCamera, ThirdPersonCameraRuntime, inspect_camera_rigs, wants_mouse_lock,
};
use plana_physics::components::{Collider, ColliderShapeKind};
use plana_world::components::{Camera, ChildOf, FollowLag, FollowLagRuntime, Projection};
use plana_world::entity::EntityId;
use plana_world::input::actions::InputBindingsParams;
use plana_world::world::TuningOwner;

use crate::{LookingGame, Session};

/// How far the middle of a character stays from a wall it touches.
const TOUCHING_M: f64 = 0.37;
const NEAR_PLANE_M: f64 = 0.1;

struct Shot {
    session: Session,
    target: EntityId,
    camera: EntityId,
}

impl Shot {
    fn new() -> Self {
        let mut session = Session::new(&LookingGame);
        let target = session.spawn_at("Target", 0.0, 0.0, 0.0);
        let camera = session.spawn_at("Camera", 0.0, 0.0, 0.0);
        session.world.insert(camera, Camera::default());
        session.world.insert(camera, Projection::default());
        Self {
            session,
            target,
            camera,
        }
    }
    fn third_person(change: impl FnOnce(&mut ThirdPersonCamera)) -> Self {
        let mut shot = Self::new();
        let mut rig = ThirdPersonCamera {
            target: Some(shot.session.world.entities().make_ref(shot.target)),
            ..ThirdPersonCamera::default()
        };
        change(&mut rig);
        shot.session.world.insert(shot.camera, rig);
        shot
    }
    fn first_person() -> Self {
        let mut shot = Self::new();
        let target = shot.session.world.entities().make_ref(shot.target);
        let rig = FirstPersonCamera {
            target: Some(target),
            ..FirstPersonCamera::default()
        };
        shot.session.world.insert(shot.camera, rig);
        shot
    }
    fn fixed_angle(change: impl FnOnce(&mut FixedAngleCamera)) -> Self {
        let mut shot = Self::new();
        let mut rig = FixedAngleCamera {
            target: Some(shot.session.world.entities().make_ref(shot.target)),
            ..FixedAngleCamera::default()
        };
        change(&mut rig);
        shot.session.world.insert(shot.camera, rig);
        shot
    }

    fn ticks(&mut self, count: u32) {
        self.session.ticks(count);
    }
    fn patch(&mut self, components: &Json) {
        self.session.patch(self.camera, components).unwrap();
    }
    fn refuses(&mut self, rig: &'static str, field: &str, value: f64) {
        let mut fields = Json::object();
        fields.set(field, value);
        let mut components = Json::object();
        components.set(rig, fields);
        self.session
            .patch(self.camera, &components)
            .expect_err("out of range");
    }
    fn aim(&mut self, yaw_deg: f32, pitch_deg: f32) {
        let camera = self.session.world.entities().make_ref(self.camera);
        self.session.world.send_request(CameraAimRequest {
            camera,
            yaw_deg: Degrees(yaw_deg),
            pitch_deg: Degrees(pitch_deg),
        });
    }
    fn fov(&self) -> f32 {
        let projection: &Projection = self.session.world.expect(self.camera);
        projection.fov_y_deg.0
    }
    fn third_run(&self) -> &ThirdPersonCameraRuntime {
        self.session.world.expect(self.camera)
    }
    fn first_run(&self) -> &FirstPersonCameraRuntime {
        self.session.world.expect(self.camera)
    }
    fn position(&self) -> WorldPosition {
        self.session.place(self.camera).position
    }
    fn forward(&self) -> Vec3 {
        self.session.place(self.camera).rotation * Vec3::NEG_Z
    }

    fn wall(&mut self, x: f64, z: f64, half_extents_m: Vec3) {
        let wall = self.session.spawn_at("Wall", x, 0.0, z);
        let collider = Collider {
            shape: ColliderShapeKind::Box,
            half_extents_m,
            ..Collider::default()
        };
        self.session.world.insert(wall, collider);
    }
    fn wall_beside(&mut self) {
        self.wall(TOUCHING_M + 0.5, 0.0, Vec3::new(0.5, 5.0, 20.0));
    }
    fn wall_behind(&mut self) {
        self.wall(0.0, TOUCHING_M + 0.5, Vec3::new(20.0, 5.0, 0.5));
    }
}

#[track_caller]
fn assert_near(value: f64, expected: f64, margin: f64) {
    assert!(
        (value - expected).abs() <= margin,
        "{value} is not {expected}"
    );
}
#[track_caller]
fn assert_direction(direction: Vec3, expected: Vec3) {
    let away = (direction - expected).length();
    assert!(away < 1e-4, "{direction:?} is not {expected:?}");
}

#[test]
fn a_spring_arm_rig_sets_the_field_of_view_and_arm_length_of_its_own_fields() {
    let mut shot = Shot::third_person(|_| {});
    shot.ticks(1);
    assert_near(shot.fov().into(), 58.0, 1e-4);
    assert_near(shot.third_run().current_arm_length_m.into(), 3.6, 1e-4);

    let changed = json_object! { "fov_deg": 75.0, "arm_length_m": 5.0 };
    shot.patch(&json_object! { "ThirdPersonCamera": changed });
    shot.ticks(1);
    assert_near(shot.fov().into(), 75.0, 1e-4);
    shot.ticks(60);
    assert_near(shot.third_run().current_arm_length_m.into(), 5.0, 0.01);

    shot.refuses("ThirdPersonCamera", "pitch_min_deg", 10.0);
    shot.refuses("ThirdPersonCamera", "pitch_max_deg", -5.0);
}

#[test]
fn a_first_person_rig_keeps_its_own_field_of_view_and_pitch_limits() {
    let mut shot = Shot::first_person();
    shot.aim(0.0, -89.0);
    shot.ticks(1);
    assert_near(shot.fov().into(), 75.0, 1e-4);
    assert_near(shot.first_run().pitch_deg.0.into(), -85.0, 1e-4);

    let changed = json_object! { "fov_deg": 50.0, "pitch_min_deg": -30.0 };
    shot.patch(&json_object! { "FirstPersonCamera": changed });
    shot.aim(0.0, -89.0);
    shot.ticks(1);
    assert_near(shot.fov().into(), 50.0, 1e-4);
    assert_near(shot.first_run().pitch_deg.0.into(), -30.0, 1e-4);
}

#[test]
fn a_rig_follows_its_start_values_until_play_begins() {
    let mut shot = Shot::third_person(|_| {});
    let edit = |shot: &mut Shot, yaw_deg: f32| {
        let rig = shot
            .session
            .world
            .get_mut::<ThirdPersonCamera>(shot.camera)
            .unwrap();
        rig.start_yaw_deg = Degrees(yaw_deg);
        rig.arm_length_m = 6.0;
        shot.ticks(1);
    };
    shot.session.paused_by_tools = true;
    shot.ticks(1);
    edit(&mut shot, 90.0);
    assert_eq!(shot.third_run().orbit_yaw_deg, Degrees(90.0));
    assert_near(shot.third_run().current_arm_length_m.into(), 6.0, 1e-4);

    shot.session.paused_by_tools = false;
    shot.ticks(3);
    edit(&mut shot, -90.0);
    assert_eq!(shot.third_run().orbit_yaw_deg, Degrees(90.0));
}

#[test]
fn a_camera_follows_a_child_where_it_is_in_the_world() {
    let mut shot = Shot::first_person();
    let body = shot.session.spawn_at("Body", 30.0, 0.0, -20.0);
    let head = shot.target;
    shot.session
        .edit_place(head, |place| place.position.y = 1.5);
    let parent = shot.session.world.entities().make_ref(body);
    shot.session.world.insert(
        head,
        ChildOf {
            parent: Some(parent),
        },
    );
    let rig = shot
        .session
        .world
        .get_mut::<FirstPersonCamera>(shot.camera)
        .unwrap();
    rig.eye_offset_m = Vec3::ZERO;

    shot.ticks(2);
    assert!(
        shot.position()
            .distance_to(WorldPosition::new(30.0, 1.5, -20.0))
            < 1e-6
    );
    shot.session
        .edit_place(body, |place| place.position.x = 34.0);
    shot.ticks(1);
    assert!(
        shot.position()
            .distance_to(WorldPosition::new(34.0, 1.5, -20.0))
            < 1e-6
    );
}

#[test]
fn look_input_turns_a_rig_only_on_ticks_that_move() {
    let mut shot = Shot::third_person(|_| {});
    shot.session.give_to_player(shot.target);
    shot.ticks(1);
    let start = shot.third_run().orbit_yaw_deg;
    shot.session.paused_by_tools = true;
    shot.session.look(10.0, 0.0);
    assert_eq!(shot.third_run().orbit_yaw_deg, start);
    shot.session.paused_by_tools = false;
    shot.session.look(10.0, 0.0);
    assert_near(shot.third_run().orbit_yaw_deg.0.into(), -2.2, 1e-4);
}

#[test]
fn the_pitch_tilts_as_a_rotation_does_and_looking_down_lowers_it() {
    let mut shot = Shot::first_person();
    shot.session.give_to_player(shot.target);
    shot.aim(30.0, 20.0);
    shot.ticks(1);
    let before = shot.forward();
    let turn = quat_from_pitch_yaw_roll_deg(Vec3::new(20.0, 30.0, 0.0));
    assert_direction(before, turn * Vec3::NEG_Z);

    shot.session.look(0.0, 10.0);
    assert!(shot.first_run().pitch_deg < Degrees(20.0));
    assert!(shot.forward().y < before.y);
}

#[test]
fn walls_beside_and_behind_the_character_keep_the_camera_out() {
    let level = |yaw_deg: f32| {
        Shot::third_person(move |rig| {
            rig.start_pitch_deg = Degrees(0.0);
            rig.start_yaw_deg = Degrees(yaw_deg);
        })
    };
    let outside = TOUCHING_M - NEAR_PLANE_M;

    for yaw_deg in [0.0, 2.0, 20.0] {
        let mut shot = level(yaw_deg);
        shot.wall_beside();
        shot.ticks(60);
        assert!(
            shot.position().x < outside,
            "looking {yaw_deg} degrees away"
        );
        let arm_length_m = shot.third_run().current_arm_length_m;
        if yaw_deg == 0.0 {
            assert_near(arm_length_m.into(), 3.6, 1e-4);
        } else if yaw_deg == 2.0 {
            assert!(arm_length_m > 3.0, "{arm_length_m}");
        }
    }

    let mut behind = level(0.0);
    behind.wall_behind();
    behind.ticks(60);
    assert!(behind.position().z < outside);
    assert!(behind.third_run().wall_occluded);

    let mut corner = level(0.0);
    corner.wall_beside();
    corner.wall_behind();
    corner.ticks(60);
    assert!(corner.position().x < outside && corner.position().z < outside);
}

#[test]
fn a_fixed_angle_rig_keeps_its_angle_and_distance_and_ignores_look_input() {
    let mut shot = Shot::fixed_angle(|rig| {
        rig.target = None;
        rig.follow_player_slot = 1;
        rig.pitch_deg = Degrees(-90.0);
        rig.distance_m = 10.0;
        rig.fov_deg = Degrees(35.0);
    });
    shot.session.edit_place(shot.target, |place| {
        place.position = WorldPosition::new(5.0, 0.0, 3.0);
    });
    shot.session.give_to_player(shot.target);
    shot.ticks(1);
    assert!(
        shot.position()
            .distance_to(WorldPosition::new(5.0, 11.0, 3.0))
            < 1e-4
    );
    assert_direction(shot.forward(), Vec3::NEG_Y);
    assert_near(shot.fov().into(), 35.0, 1e-4);
    shot.session.look(50.0, 20.0);
    assert_direction(shot.forward(), Vec3::NEG_Y);

    let side = json_object! { "yaw_deg": 90.0, "pitch_deg": 0.0 };
    shot.patch(&json_object! { "FixedAngleCamera": side });
    shot.session
        .edit_place(shot.target, |place| place.position.x = 8.0);
    shot.ticks(1);
    assert_direction(shot.forward(), Vec3::NEG_X);
    assert!(
        shot.position()
            .distance_to(WorldPosition::new(18.0, 1.0, 3.0))
            < 1e-4
    );
    shot.refuses("FixedAngleCamera", "pitch_deg", 95.0);
}

const SPEED_MPS: f64 = 3.0;

impl Shot {
    fn run(&mut self, ticks: u32) {
        for _ in 0..ticks {
            self.session
                .edit_place(self.target, |place| place.position.x += SPEED_MPS / 60.0);
            self.ticks(1);
        }
    }
    fn trails_by(&self, offset_x: f64) -> f64 {
        self.session.place(self.target).position.x + offset_x - self.position().x
    }
}

fn camera_trails(make: &dyn Fn() -> Shot, offset_x: f64) {
    let running = || {
        let mut shot = make();
        shot.session.world.insert(shot.camera, FollowLag::default());
        shot.ticks(1);
        assert_near(shot.trails_by(offset_x), 0.0, 1e-4);
        shot.run(120);
        assert_near(shot.trails_by(offset_x), SPEED_MPS / 10.0, 0.03);
        shot
    };

    let mut stops = running();
    stops.ticks(90);
    assert_near(stops.trails_by(offset_x), 0.0, 1e-3);

    let mut fast = running();
    let lag = fast
        .session
        .world
        .get_mut::<FollowLag>(fast.camera)
        .unwrap();
    lag.max_distance_m = 0.1;
    fast.run(2);
    assert_near(fast.trails_by(offset_x), 0.1, 1e-4);

    let mut teleports = running();
    teleports.session.edit_place(teleports.target, |place| {
        place.position.x += 100.0;
        place.mark_teleported();
    });
    teleports.ticks(1);
    assert_near(teleports.trails_by(offset_x), 0.0, 1e-4);

    let mut cuts = running();
    let camera = cuts.session.world.get_mut::<Camera>(cuts.camera).unwrap();
    camera.cut_serial += 1;
    cuts.run(1);
    assert_near(cuts.trails_by(offset_x), 0.0, 1e-4);

    let mut paused = running();
    paused.session.paused_by_tools = true;
    let held_at = paused.position().x;
    paused.ticks(5);
    assert_near(paused.position().x, held_at, 1e-6);

    let mut without = running();
    without.session.world.remove::<FollowLag>(without.camera);
    without.run(1);
    assert_near(without.trails_by(offset_x), 0.0, 1e-4);
}

#[test]
fn a_camera_with_a_lag_trails_a_moving_target_and_catches_up() {
    camera_trails(&|| Shot::third_person(|_| {}), 0.36);
    camera_trails(&|| Shot::fixed_angle(|_| {}), 0.0);
}

#[test]
fn a_trailing_camera_never_enters_a_wall_its_target_has_passed() {
    let mut shot = Shot::third_person(|rig| rig.start_pitch_deg = Degrees(0.0));
    let lag = FollowLag {
        catch_up_rate_per_sec: 2.0,
        ..FollowLag::default()
    };
    shot.session.world.insert(shot.camera, lag);
    shot.run(60);
    // The point 1 m behind the target is still in the wall.
    let target_x = shot.session.place(shot.target).position.x;
    let wall_face_x = target_x - TOUCHING_M;
    shot.wall(wall_face_x - 0.5, 0.0, Vec3::new(0.5, 5.0, 20.0));
    shot.ticks(2);
    let run: &FollowLagRuntime = shot.session.world.expect(shot.camera);
    let pivot_x = target_x + f64::from(run.behind_m.x);
    assert!(pivot_x > wall_face_x + 0.22 && pivot_x < target_x);
    assert!(shot.position().x > wall_face_x);
}

#[test]
fn a_new_target_starts_the_look_over_with_a_cut() {
    let mut shot = Shot::third_person(|rig| rig.start_yaw_deg = Degrees(45.0));
    shot.ticks(1);
    let first_serial = shot.session.place(shot.camera).teleport_serial;
    assert_eq!(first_serial, 0, "the first one it follows is no cut");
    shot.aim(120.0, 0.0);
    shot.ticks(1);
    let other = shot.session.spawn_at("Other", 9.0, 0.0, 0.0);
    let other = shot.session.world.entities().make_ref(other);
    let rig = shot
        .session
        .world
        .get_mut::<ThirdPersonCamera>(shot.camera)
        .unwrap();
    rig.target = Some(other);
    shot.ticks(1);
    assert_eq!(shot.third_run().orbit_yaw_deg, Degrees(45.0));
    assert_eq!(shot.session.place(shot.camera).teleport_serial, 1);
}

#[test]
fn a_rig_that_follows_somebody_takes_the_mouse_unless_the_context_says_otherwise() {
    let mut shot = Shot::first_person();
    shot.session
        .world
        .register_tuning::<InputBindingsParams>(TuningOwner::Game);
    shot.ticks(1);
    let world = &mut shot.session.world;
    assert!(wants_mouse_lock(world));
    let report = inspect_camera_rigs(world);
    assert_eq!(report["active_rigs"].as_i64(), Some(1));

    let free = json_object! { "Default": json_object! { "mouse_mode": "Free" } };
    world
        .patch_tuning("input_bindings", &json_object! { "contexts": free })
        .unwrap();
    assert!(!wants_mouse_lock(world));
    let rig = world.get_mut::<FirstPersonCamera>(shot.camera).unwrap();
    rig.enabled = false;
    let report = inspect_camera_rigs(world);
    assert_eq!(report["active_rigs"].as_i64(), Some(0));
}

#[test]
fn a_rig_without_a_target_stays_where_it_is() {
    let mut shot = Shot::third_person(|rig| rig.target = None);
    shot.session.edit_place(shot.camera, |place| {
        place.position = WorldPosition::new(-40.0, 0.0, 0.0);
    });
    shot.ticks(3);
    assert_eq!(shot.position(), WorldPosition::new(-40.0, 0.0, 0.0));
}

#[test]
fn a_first_person_view_begins_where_its_character_faces() {
    for is_child in [false, true] {
        let mut shot = Shot::first_person();
        let quarter = Quat::from_axis_angle(Vec3::Y, 90_f32.to_radians());
        let mut turned = shot.target;
        if is_child {
            turned = shot.session.spawn_at("Car", 0.0, 0.0, 0.0);
            let parent = Some(shot.session.world.entities().make_ref(turned));
            shot.session.world.insert(shot.target, ChildOf { parent });
        }
        shot.session
            .edit_place(turned, |place| place.rotation = quarter);
        shot.session.paused_by_tools = true;
        shot.ticks(1);
        shot.session.paused_by_tools = false;
        shot.ticks(1);
        assert_direction(shot.forward(), Vec3::NEG_X);
        // From then on the look input alone turns it.
        shot.session
            .edit_place(turned, |place| place.rotation = Quat::IDENTITY);
        shot.ticks(2);
        assert_direction(shot.forward(), Vec3::NEG_X);
    }
}
