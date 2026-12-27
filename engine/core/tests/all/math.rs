use std::f32::consts::{FRAC_PI_2, FRAC_PI_4};

use plana_core::math::{
    Mat3, Mat4, Quat, Vec2, Vec3, Vec4, WorldPosition, cross_triangle, extract_rotation,
    move_toward, normalize_or_identity, quat_from_pitch_yaw_roll_deg, rotation_facing,
    safe_normalize_quat, shortest_arc_rotation, slerp_shortest, smoothing_blend, yaw_forward,
    yaw_forward_xz, yaw_pitch_forward, yaw_rad_of, yaw_rad_of_xz, yaw_right,
};

use crate::{assert_near, assert_near3};

#[test]
fn positions_keep_sub_millimeters_at_open_world_distances() {
    let camera = WorldPosition::new(250_000.0, 120.5, -180_000.0);
    let offset = Vec3::new(0.0025, 1.75, -0.005);
    let entity = camera.translated(offset);
    assert_near3(entity.offset_from(camera).as_vec3(), offset, 1e-6);
    assert!((camera.distance_to(entity) - f64::from(offset.length())).abs() < 1e-5);
}

#[test]
fn the_engine_faces_minus_z_with_x_on_its_right_and_y_up() {
    assert_eq!(Vec3::FORWARD, Vec3::new(0.0, 0.0, -1.0));
    assert_near3(Vec3::RIGHT.cross(Vec3::UP), -Vec3::FORWARD, 0.0);
    assert_near3(Vec3::FORWARD.cross(Vec3::UP), Vec3::RIGHT, 0.0);
}

#[test]
fn a_positive_yaw_turns_left_like_a_rotation_about_up() {
    assert_near3(yaw_forward(0.0), Vec3::FORWARD, 1e-6);
    assert_near3(yaw_forward(FRAC_PI_2), -Vec3::RIGHT, 1e-6);
    assert_near3(yaw_right(FRAC_PI_2), Vec3::FORWARD, 1e-6);
    for yaw_rad in [-2.5, -0.4, 0.3, 1.2, 3.0] {
        let turn = Quat::from_axis_angle(Vec3::UP, yaw_rad);
        assert_near3(yaw_forward(yaw_rad), turn * Vec3::FORWARD, 1e-6);
        assert_near3(yaw_right(yaw_rad), turn * Vec3::RIGHT, 1e-6);
        assert_near(yaw_rad_of(yaw_forward(yaw_rad) * 3.0), yaw_rad, 1e-5);
        let (level, xz) = (yaw_forward(yaw_rad), yaw_forward_xz(yaw_rad));
        assert_eq!((xz.x, xz.y), (level.x, level.z));
        assert_near(yaw_rad_of_xz(xz * 2.0), yaw_rad, 1e-5);
    }
}

#[test]
fn a_yaw_and_pitch_face_where_a_transform_with_them_does() {
    assert!(yaw_pitch_forward(0.0, 0.35).y > 0.0);
    for (yaw, pitch) in [(0.0, 20.0), (135.0, -40.0), (-60.0, 75.0_f32)] {
        let rotation = quat_from_pitch_yaw_roll_deg(Vec3::new(pitch, yaw, 0.0));
        let forward = yaw_pitch_forward(f32::to_radians(yaw), pitch.to_radians());
        assert_near3(forward, rotation * Vec3::FORWARD, 1e-6);
    }
}

#[test]
fn facing_a_direction_never_rolls() {
    assert_near3(
        rotation_facing(Vec3::FORWARD * 2.0) * Vec3::UP,
        Vec3::UP,
        1e-6,
    );
    for direction in [
        yaw_forward(0.8),
        Vec3::new(0.3, -0.8, 0.5),
        Vec3::new(-0.55, 0.8, -0.65),
    ] {
        let rotation = rotation_facing(direction);
        assert_near3(rotation * Vec3::FORWARD, direction.normalize(), 1e-6);
        assert_near((rotation * Vec3::RIGHT).y, 0.0, 1e-6);
        assert!((rotation * Vec3::UP).y > 0.0);
    }
    assert_near3(rotation_facing(-Vec3::UP) * Vec3::FORWARD, -Vec3::UP, 1e-6);
    assert_near3(
        rotation_facing(Vec3::ZERO) * Vec3::FORWARD,
        Vec3::FORWARD,
        1e-6,
    );
}

#[test]
fn the_shortest_arc_turns_one_direction_onto_another() {
    let axes = [Vec3::RIGHT, Vec3::UP, Vec3::FORWARD];
    let slanted = Vec3::new(1.0, 1.0, -1.0).normalize();
    let opposite = axes.map(|axis| (axis, -axis, 180.0));
    let others = [
        (Vec3::UP, Vec3::UP, 0.0),
        (Vec3::UP, Vec3::RIGHT, 90.0),
        (Vec3::FORWARD, slanted, 54.7356),
    ];
    for (from, to, angle_deg) in opposite.into_iter().chain(others) {
        let turn = shortest_arc_rotation(from, to);
        assert_near(turn.dot(turn), 1.0, 1e-6);
        assert_near3(turn * from, to, 1e-5);
        assert_near(
            (2.0 * turn.w.abs().min(1.0).acos()).to_degrees(),
            angle_deg,
            1e-2,
        );
    }
    // The axis of a half turn is at right angles to the direction it turns.
    let half_turn = shortest_arc_rotation(Vec3::RIGHT, -Vec3::RIGHT);
    assert_near(half_turn.x, 0.0, 1e-6);
    assert_near(half_turn.z.abs(), 1.0, 1e-6);
}

#[test]
fn blended_rotations_take_the_short_way_and_stay_between_the_two() {
    let turn = Quat::from_axis_angle(Vec3::UP, FRAC_PI_2);
    let blended = |to, alpha| slerp_shortest(Quat::IDENTITY, to, alpha);
    assert_near(
        blended(-turn, 0.5)
            .dot(Quat::from_axis_angle(Vec3::UP, FRAC_PI_4))
            .abs(),
        1.0,
        1e-6,
    );
    assert_near(blended(turn, 2.0).dot(turn).abs(), 1.0, 1e-6);
    assert_near(blended(turn, -1.0).dot(Quat::IDENTITY).abs(), 1.0, 1e-6);
}

#[test]
fn a_rotation_that_makes_no_sense_becomes_none() {
    let broken = Quat::from_xyzw(0.0, 0.0, 0.0, f32::NAN);
    let zero = Quat::from_xyzw(0.0, 0.0, 0.0, 0.0);
    assert_eq!([broken, zero].map(safe_normalize_quat), [Quat::IDENTITY; 2]);
    assert_eq!(normalize_or_identity(zero), Quat::IDENTITY);
    assert!(normalize_or_identity(broken).w.is_nan());
    assert_eq!(
        safe_normalize_quat(Quat::from_xyzw(0.0, 0.0, 0.0, 2.0)),
        Quat::IDENTITY
    );
}

#[test]
fn the_rotation_of_a_mirrored_and_stretched_matrix_is_still_a_rotation() {
    let turn = Quat::from_axis_angle(Vec3::UP, FRAC_PI_2);
    let matrix = Mat4::from_scale_rotation_translation(
        Vec3::new(-2.0, 3.0, 0.5),
        turn,
        Vec3::new(5.0, 6.0, 7.0),
    );
    let extracted = extract_rotation(&matrix);
    assert_near(extracted.dot(extracted), 1.0, 1e-6);
    assert_near(Mat3::from_quat(extracted).determinant(), 1.0, 1e-5);
    assert_near(
        extract_rotation(&Mat4::from_quat(turn)).dot(turn).abs(),
        1.0,
        1e-6,
    );
    let flat =
        Mat4::from_scale_rotation_translation(Vec3::new(0.0, 1.0, 1.0), Quat::IDENTITY, Vec3::ZERO);
    assert_eq!(extract_rotation(&flat), Quat::IDENTITY);
}

#[test]
fn a_composed_transform_is_exactly_the_product_of_its_parts() {
    for step in 0..200 {
        let angle = step as f32 * 0.37;
        let translation = Vec3::new(angle.sin() * 120.0, angle, -3.0 * angle);
        let rotation = Quat::from_axis_angle(Vec3::new(angle.cos(), 0.3, 0.7).normalize(), angle);
        let scale = Vec3::new(0.5 + angle, -1.0, (step % 3) as f32);
        let [x, y, z] = scale.to_array();
        let stretch = Mat4([
            Vec4::new(x, 0.0, 0.0, 0.0),
            Vec4::new(0.0, y, 0.0, 0.0),
            Vec4::new(0.0, 0.0, z, 0.0),
            Vec4::new(0.0, 0.0, 0.0, 1.0),
        ]);
        let product = Mat4::from_translation(translation) * Mat4::from_quat(rotation) * stretch;
        assert_eq!(
            Mat4::from_scale_rotation_translation(scale, rotation, translation),
            product
        );
    }
}

#[test]
fn smoothing_covers_the_same_way_in_one_long_step_as_in_two_short_ones() {
    let (half, whole) = (smoothing_blend(4.0, 0.1), smoothing_blend(4.0, 0.2));
    assert_near(half + (1.0 - half) * half, whole, 1e-6);
    assert_near(whole, 0.550_671, 1e-6);
    assert_eq!(smoothing_blend(4.0, 0.0), 0.0);
    assert_eq!(
        [(0.0, 5.0), (5.0, 0.0), (4.5, 5.0)].map(|(from, to)| move_toward(from, to, 1.0)),
        [1.0, 4.0, 5.0]
    );
}

#[test]
fn a_line_crosses_a_triangle_inside_its_edges_only() {
    let triangle = [Vec3::ZERO, Vec3::RIGHT, Vec3::UP];
    let cross = |x, y, direction| cross_triangle(Vec2::new(x, y).extend(2.0), direction, triangle);
    let hit = cross(0.25, 0.5, Vec3::FORWARD);
    assert!(hit.is_inside() && hit.determinant > 0.0);
    assert_eq!((hit.along, hit.u, hit.v), (2.0, 0.25, 0.5));
    assert!(
        !cross(0.75, 0.5, Vec3::FORWARD).is_inside()
            && !cross(-0.1, 0.5, Vec3::FORWARD).is_inside()
    );
    assert!(cross(0.25, 0.5, -Vec3::FORWARD).along < 0.0);
    assert_eq!(cross(0.25, 0.5, Vec3::RIGHT).determinant, 0.0);
}
