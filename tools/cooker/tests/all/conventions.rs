//! How axes and units of other programs become the engine's.

use std::f32::consts::{FRAC_PI_4, FRAC_PI_8};

use plana_cooker::axes::{
    CameraOrbit, TURN_TO_ENGINE_FORWARD, mmd_camera_to_engine, mmd_light_travel_to_rotation,
    mmd_position_to_gltf, mmd_rotation_to_gltf, turn_rotation_to_engine_forward,
    turn_to_engine_forward, unity_vector_to_gltf,
};
use plana_core::math::{Quat, Vec3};

use crate::assert_near;

#[track_caller]
fn assert_same(a: Vec3, b: Vec3) {
    assert!((a - b).length() <= 1e-5, "{a:?} is not {b:?}");
}

fn camera_position(orbit: &CameraOrbit) -> Vec3 {
    let [x, y, z] = orbit.orbit_angles_rad;
    let turn = Quat::from_axis_angle(Vec3::UP, y)
        * Quat::from_axis_angle(Vec3::RIGHT, x)
        * Quat::from_axis_angle(Vec3::new(0.0, 0.0, 1.0), z);
    Vec3::from(orbit.target_m) + turn * (Vec3::FORWARD * orbit.distance_m)
}

#[test]
fn mmd_positions_are_in_units_of_8_cm_and_mirror_z() {
    assert_same(
        mmd_position_to_gltf([1.0, 2.0, 3.0]),
        Vec3::new(0.08, 0.16, -0.24),
    );
    // An MMD model faces -Z: its nose is at negative Z. A converted PMX model faces glTF +Z like every glTF model.
    let nose = mmd_position_to_gltf([0.0, 20.0, -1.0]);
    assert!(nose.z > 0.0);
    assert_near(nose.y, 1.6, 1e-5);
}

#[test]
fn turning_an_mmd_point_then_mirroring_it_is_mirroring_it_then_turning() {
    let mirror = |v: Vec3| Vec3::new(v.x, v.y, -v.z);
    let point = Vec3::new(0.2, -0.5, 0.9);
    for turn in [
        Quat::from_axis_angle(Vec3::RIGHT, 0.7),
        Quat::from_axis_angle(Vec3::UP, -1.2),
        Quat::from_axis_angle(Vec3::new(0.0, 0.0, 1.0), 0.4),
        Quat::from_axis_angle(Vec3::new(0.3, -0.8, 0.5).normalize(), 2.1),
    ] {
        assert_same(
            mmd_rotation_to_gltf(turn) * mirror(point),
            mirror(turn * point),
        );
    }
    // 45 degrees about MMD +Y is 45 degrees about glTF -Y.
    let turn = mmd_rotation_to_gltf(Quat::from_axis_angle(Vec3::UP, FRAC_PI_4));
    assert_near(turn.y, -FRAC_PI_8.sin(), 1e-5);
    assert_near(turn.w, FRAC_PI_8.cos(), 1e-5);
}

/// The MMD stage faces -Z like the engine, so a camera in front of a character at the origin lands on engine -Z.
#[test]
fn a_vmd_camera_at_a_negative_distance_is_in_front_and_a_negative_x_angle_looks_down() {
    let front = mmd_camera_to_engine([0.0, 10.0, 0.0], [0.0; 3], -45.0);
    assert_near(front.distance_m, 3.6, 1e-5);
    assert_same(camera_position(&front), Vec3::new(0.0, 0.8, -3.6));

    let above = camera_position(&mmd_camera_to_engine(
        [0.0, 10.0, 0.0],
        [-0.5, 0.0, 0.0],
        -45.0,
    ));
    assert!(above.y > 1.8 && above.z < 0.0);

    let turned = mmd_camera_to_engine([1.0, 2.0, 3.0], [0.1, 0.2, 0.3], -10.0);
    assert_eq!(turned.orbit_angles_rad, [-0.1, 0.2, 0.3]);
    assert_same(turned.target_m.into(), Vec3::new(-0.08, 0.16, 0.24));
}

#[test]
fn a_vmd_light_faces_the_way_that_its_light_travels() {
    // Light travelling (-0.5, -1, 0.5) in MMD travels (0.5, -1, 0.5) once X is mirrored.
    let turn = mmd_light_travel_to_rotation([-0.5, -1.0, 0.5]);
    assert_same(turn * Vec3::FORWARD, Vec3::new(0.5, -1.0, 0.5).normalize());
    assert_near((turn * Vec3::RIGHT).y, 0.0, 1e-6);
    let without_direction = mmd_light_travel_to_rotation([0.0; 3]);
    assert_same(without_direction * Vec3::FORWARD, -Vec3::UP);
}

#[test]
fn unity_vectors_mirror_z() {
    let gltf = unity_vector_to_gltf(Vec3::new(0.1, 0.2, 0.3));
    assert_same(gltf, Vec3::new(0.1, 0.2, -0.3));
    assert!(unity_vector_to_gltf(Vec3::ZERO).z.is_sign_positive());
}

/// A glTF character faces +Z with its left hand at +X. In the engine it faces -Z with +X as its right.
#[test]
fn gltf_models_turn_around_to_face_forward() {
    let face = turn_to_engine_forward(Vec3::new(0.0, 1.6, 0.1));
    assert_same(face, Vec3::new(0.0, 1.6, -0.1));
    let left_hand = turn_to_engine_forward(Vec3::new(0.7, 1.4, 0.0));
    assert_same(left_hand, Vec3::new(-0.7, 1.4, 0.0));
    assert!(turn_to_engine_forward(Vec3::UP).z.is_sign_positive());

    let point = Vec3::new(0.3, 1.0, -0.1);
    let turned = turn_to_engine_forward(point);
    assert_same(
        turn_rotation_to_engine_forward(Quat::IDENTITY) * point,
        turned,
    );
    assert_same(TURN_TO_ENGINE_FORWARD.transform_point3(point), turned);
}
