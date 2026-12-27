use plana_core::angle::Radians;
use plana_core::math::{Quat, Vec3, yaw_pitch_forward};
use plana_gameplay::camera_rig::{ThirdPersonCamera, ThirdPersonCameraRuntime};
use plana_physics::components::Collider;
use plana_world::components::Transform;

use crate::session::Session;

#[test]
fn a_character_climbs_stairs() {
    let mut session = Session::new();
    session.ticks(10);
    assert!(session.character().is_grounded);
    session.place_player(-7.0, 0.02, -1.8, 0.0);
    let mut highest_m: f64 = 0.0;
    for _ in 0..180 {
        session.walk_forward(1);
        highest_m = highest_m.max(session.at().y);
    }
    assert!(highest_m > 0.75, "{highest_m} m");
}

#[test]
fn the_camera_comes_closer_in_front_of_a_wall_and_goes_back_without_moving_the_player() {
    let mut session = Session::new();
    session.place_player(0.0, 0.02, 8.0, 0.0);
    session.ticks(10);
    let camera = session.named("PlayerCamera");
    let arm_m = session.get::<ThirdPersonCamera>(camera).arm_length_m;
    let look = |session: &Session| session.get::<ThirdPersonCameraRuntime>(camera).clone();
    for _ in 0..60 {
        if look(&session).wall_occluded {
            session.ticks(1);
        }
    }
    let free = look(&session);
    assert!(!free.wall_occluded);
    assert!((free.current_arm_length_m - arm_m).abs() < 1e-3);

    let Radians(yaw) = free.orbit_yaw_deg.into();
    let Radians(pitch) = free.orbit_pitch_deg.into();
    let direction = yaw_pitch_forward(yaw, pitch);
    let pivot = session
        .position(camera)
        .translated(direction * free.current_arm_length_m);
    let standing = session.at();
    let world = session.world_and_edits().0;
    let wall = world.spawn("CameraOccluderWall");
    world.insert(
        wall,
        Transform {
            position: pivot.translated(-direction * (arm_m * 0.45)),
            rotation: Quat::from_axis_angle(Vec3::UP, yaw),
            ..Transform::default()
        },
    );
    world.insert(
        wall,
        Collider {
            half_extents_m: Vec3::new(0.9, 0.6, 0.15),
            ..Collider::default()
        },
    );
    let still_ticks = |session: &mut Session, ticks: u32| {
        for _ in 0..ticks {
            session.ticks(1);
            assert!(session.at().distance_to(standing) < 0.05);
        }
    };
    still_ticks(&mut session, 4);
    assert!(look(&session).wall_occluded);
    assert!(look(&session).current_arm_length_m < arm_m * 0.75);

    session.world_and_edits().0.despawn(wall);
    still_ticks(&mut session, 30);
    assert!(!look(&session).wall_occluded);
    assert!(look(&session).current_arm_length_m > arm_m * 0.97);
}
