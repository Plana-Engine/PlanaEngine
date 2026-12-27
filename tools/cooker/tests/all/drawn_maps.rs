//! The maps that the cook draws itself: the shade of a face and of hair.

use std::f32::consts::TAU;

use plana_cooker::face_shade::{FaceShadeLandmarks, draw_face_shade};
use plana_cooker::hair_shade::draw_hair_shade;
use plana_cooker::texel_positions::UvVertex;
use plana_cooker::texture::{DecodedImage, Pixels};
use plana_core::math::{Vec2, Vec3};

use crate::assert_fails;

const HALF_WIDTH_M: f32 = 0.08;
const LOW_M: f32 = 1.0;
const HIGH_M: f32 = 1.2;
const LANDMARKS: FaceShadeLandmarks = FaceShadeLandmarks {
    eye_height_m: 1.12,
    nose_tip_height_m: 1.08,
    mouth_height_m: 1.05,
    chin_height_m: 1.02,
};

fn texels_of(map: &DecodedImage) -> &[[u8; 4]] {
    let Pixels::Rgba8(bytes) = &map.pixels else {
        panic!("a drawn map has 8 bits per channel");
    };
    bytes.as_chunks().0
}

/// A flat face over the UV square up to this u.
fn face(last_u: f32) -> [[UvVertex; 3]; 2] {
    let at = |right: f32, down: f32| UvVertex {
        position_m: Vec3::new(
            HALF_WIDTH_M * (2.0 * right - 1.0),
            HIGH_M + (LOW_M - HIGH_M) * down,
            -0.1,
        ),
        uv: Vec2::new(right * last_u, down),
    };
    let (first, last) = (at(0.0, 0.0), at(1.0, 1.0));
    [[first, at(1.0, 0.0), last], [first, last, at(0.0, 1.0)]]
}

/// The light angle at which a point falls into shade.
fn limit_deg(map: &DecodedImage, x_m: f32, y_m: f32) -> f32 {
    let column = ((x_m / HALF_WIDTH_M * 0.5 + 0.5) * map.width as f32) as usize;
    let row = ((HIGH_M - y_m) / (HIGH_M - LOW_M) * map.height as f32) as usize;
    let value = texels_of(map)[row * map.width as usize + column][0];
    (1.0 - 2.0 * f32::from(value) / 255.0).acos().to_degrees()
}

#[test]
fn the_shade_closes_over_a_face_as_the_light_goes_round_to_its_left() {
    let map = draw_face_shade(LANDMARKS, &face(1.0)).unwrap();
    let mouth_m = LANDMARKS.mouth_height_m;
    let far_jaw = limit_deg(&map, 0.06, mouth_m);
    let middle = limit_deg(&map, 0.0, mouth_m);
    let near_jaw = limit_deg(&map, -0.06, mouth_m);
    assert!(far_jaw < 50.0, "{far_jaw}");
    assert!((85.0..105.0).contains(&middle), "{middle}");
    assert!(near_jaw > 145.0, "{near_jaw}");

    let under_far_eye = limit_deg(&map, 0.04, 1.09);
    let beside_nose = limit_deg(&map, 0.012, 1.085);
    assert!(under_far_eye > 85.0, "{under_far_eye}");
    assert!(beside_nose < 75.0, "{beside_nose}");
}

#[test]
fn a_face_that_cannot_get_a_shade_is_refused_with_the_reason() {
    let swapped = FaceShadeLandmarks {
        mouth_height_m: LANDMARKS.eye_height_m,
        ..LANDMARKS
    };
    for (landmarks, triangles, expected) in [
        (LANDMARKS, &face(0.7)[..], "must mirror about u = 0.5"),
        (swapped, &face(1.0), "from high to low"),
        (LANDMARKS, &[], "no part of the face"),
    ] {
        assert_fails(draw_face_shade(landmarks, triangles), expected);
    }
}

/// An upright tube of hair unrolled over the whole map, with the crown on top.
fn hair() -> Vec<[UvVertex; 3]> {
    const SIDES: u32 = 64;
    const RADIUS_M: f32 = 0.1;
    const LENGTH_M: f32 = 0.4;
    let corner = |side: u32, down: f32| {
        let u = side as f32 / SIDES as f32;
        let (sin, cos) = (u * TAU).sin_cos();
        UvVertex {
            position_m: Vec3::new(cos * RADIUS_M, 1.5 - down * LENGTH_M, sin * RADIUS_M),
            uv: Vec2::new(u, down),
        }
    };
    let side = |side| {
        let (top, bottom) = (corner(side, 0.0), corner(side + 1, 1.0));
        [
            [top, corner(side + 1, 0.0), bottom],
            [top, bottom, corner(side, 1.0)],
        ]
    };
    (0..SIDES).flat_map(side).collect()
}

#[test]
fn the_shade_of_hair_runs_down_in_locks_that_meet_at_the_crown() {
    const LOCK_COUNT: u32 = 8;
    let map = draw_hair_shade(LOCK_COUNT, &hair()).unwrap();
    let texels = texels_of(&map);
    let bias = |x: u32, y: u32| i32::from(texels[(y * map.width + x) as usize][1]);
    let middle: Vec<i32> = (0..map.width).map(|x| bias(x, map.height / 2)).collect();
    let mut rises = 0;
    let mut is_above = false;
    for (x, &value) in (0..).zip(&middle) {
        assert!((value - bias(x, map.height - 9)).abs() <= 2);
        assert!((bias(x, 1) - 128).abs() <= 2);
        rises += u32::from(!is_above && value > 140);
        is_above = value > 140 || (is_above && value > 116);
    }
    assert!(middle.iter().any(|&bias| bias < 110));
    assert!(middle.iter().any(|&bias| bias > 150));
    assert!(
        (LOCK_COUNT / 2..=LOCK_COUNT * 3).contains(&rises),
        "{rises}"
    );
}

#[test]
fn hair_without_triangles_or_with_a_wrong_number_of_locks_is_refused() {
    assert_fails(draw_hair_shade(8, &[]), "at least one lock");
    assert_fails(draw_hair_shade(0, &hair()), "at least one lock");
    assert_fails(draw_hair_shade(u32::MAX, &hair()), "locks at most");
}
