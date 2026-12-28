//! The maps that the cook draws itself: the shade of a face and of hair.

use plana_cooker::face_landmarks::{
    FaceLandmarks, FacePoint, find_face_by_expressions, find_face_by_eyes, find_visible_eyes,
};
use plana_cooker::face_shade::{draw_face_shade, mirror_painted_shade};
use plana_cooker::hair_shade::draw_hair_shade;
use plana_cooker::texel_positions::UvVertex;
use plana_cooker::texture::{DecodedImage, Pixels};
use plana_core::math::{Vec2, Vec3};

use crate::assert_fails;

const HALF_WIDTH_M: f32 = 0.08;
const LOW_M: f32 = 1.0;
const HIGH_M: f32 = 1.2;
const LANDMARKS: FaceLandmarks = FaceLandmarks {
    eye_height_m: 1.12,
    eye_side_m: 0.05,
    eye_half_width_m: 0.016,
    lower_lid_height_m: 1.11,
    nose_tip_height_m: 1.08,
    mouth_height_m: 1.05,
    chin_height_m: 1.02,
};

fn texels_of(map: &DecodedImage) -> &[[u8; 4]] {
    let Pixels::Rgba8(bytes) = &map.pixels else {
        panic!("this map has 8 bits per channel");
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
fn limit_deg(map: &DecodedImage, channel: usize, x_m: f32, y_m: f32) -> f32 {
    let column = ((x_m / HALF_WIDTH_M * 0.5 + 0.5) * map.width as f32) as usize;
    let row = ((HIGH_M - y_m) / (HIGH_M - LOW_M) * map.height as f32) as usize;
    let Pixels::Rgba32F(values) = &map.pixels else {
        panic!("a face shade has more than 8 bits per channel");
    };
    let value = values[(row * map.width as usize + column) * 4 + channel];
    (1.0 - 2.0 * value).acos().to_degrees()
}

#[test]
fn the_shade_closes_over_a_face_as_the_light_goes_round_to_its_left() {
    let map = draw_face_shade(LANDMARKS, &face(1.0)).unwrap();
    let mouth_m = LANDMARKS.mouth_height_m;
    let far_jaw = limit_deg(&map, 0, 0.06, mouth_m);
    let middle = limit_deg(&map, 0, 0.0, mouth_m);
    let near_jaw = limit_deg(&map, 0, -0.06, mouth_m);
    assert!(far_jaw < 50.0, "{far_jaw}");
    assert!((85.0..105.0).contains(&middle), "{middle}");
    assert!(near_jaw > 145.0, "{near_jaw}");

    let under_far_eye = limit_deg(&map, 0, 0.046, 1.098);
    let beside_nose = limit_deg(&map, 0, 0.012, 1.085);
    assert!(under_far_eye > 85.0, "{under_far_eye}");
    assert!(beside_nose < 75.0, "{beside_nose}");
}

#[test]
fn light_from_the_right_shades_the_mirror_image_in_alpha() {
    // The UVs need not mirror for it.
    for last_u in [1.0, 0.7] {
        let map = draw_face_shade(LANDMARKS, &face(last_u)).unwrap();
        for (x_m, y_m) in [(0.06, 1.05), (0.012, 1.085), (-0.03, 1.09)] {
            let on_map = |x_m: f32| (x_m + HALF_WIDTH_M) * last_u - HALF_WIDTH_M;
            let from_left = limit_deg(&map, 0, on_map(x_m), y_m);
            let from_right = limit_deg(&map, 3, on_map(-x_m), y_m);
            assert!(
                (from_left - from_right).abs() < 3.0,
                "{from_left}, {from_right}"
            );
        }
    }

    let mut painted = DecodedImage {
        width: 2,
        height: 1,
        pixels: Pixels::Rgba8(vec![10, 0, 0, 255, 200, 0, 0, 255]),
    };
    mirror_painted_shade(&mut painted);
    assert_eq!(texels_of(&painted), [[10, 0, 0, 200], [200, 0, 0, 10]]);
}

/// A face that is flat but for its nose, lips and chin: the upper lids go down when it blinks, and all under the middle
/// of the mouth goes down when it opens.
fn face_points() -> Vec<FacePoint> {
    let mut points = Vec::new();
    for row in 0..=100 {
        for column in -40..=40 {
            let (x_m, y_m) = (column as f32 * 0.002, 1.0 + row as f32 * 0.002);
            let is_chin = y_m < 1.021;
            let is_nose = (y_m - 1.08).abs() < 0.001 && column == 0;
            let is_lid = (y_m - 1.13).abs() < 0.001 && (0.034..0.067).contains(&x_m.abs());
            points.push(FacePoint {
                position_m: Vec3::new(x_m, y_m, if is_nose { -0.12 } else { -0.1 }),
                normal: if is_chin { Vec3::NEG_Y } else { Vec3::NEG_Z },
                blink_m: Vec3::new(0.0, if is_lid { -0.02 } else { 0.0 }, 0.0),
                mouth_open_m: Vec3::new(0.0, if y_m < 1.051 { -0.01 } else { 0.0 }, 0.0),
            });
        }
    }
    points
}

fn assert_landmarks(found: FaceLandmarks, expected: FaceLandmarks, tolerance_m: f32) {
    for (found, expected) in [
        (found.eye_height_m, expected.eye_height_m),
        (found.eye_side_m, expected.eye_side_m),
        (found.eye_half_width_m, expected.eye_half_width_m),
        (found.lower_lid_height_m, expected.lower_lid_height_m),
        (found.nose_tip_height_m, expected.nose_tip_height_m),
        (found.mouth_height_m, expected.mouth_height_m),
        (found.chin_height_m, expected.chin_height_m),
    ] {
        assert!(
            (found - expected).abs() < tolerance_m,
            "{found}, {expected}"
        );
    }
}

#[test]
fn a_face_shows_its_landmarks_when_it_blinks_and_opens_its_mouth() {
    let points = face_points();
    let found = find_face_by_expressions(&points).unwrap();
    assert_landmarks(found, LANDMARKS, 0.002);

    let mut without_blink = points.clone();
    without_blink
        .iter_mut()
        .for_each(|point| point.blink_m = Vec3::ZERO);
    assert_eq!(find_face_by_expressions(&without_blink), None);
    assert_eq!(find_face_by_expressions(&points[..81 * 50]), None);
    assert_eq!(find_face_by_expressions(&[]), None);
}

/// A wall across the model, at this depth, as squares of 2 mm where `is_solid` says so.
fn wall(z_m: f32, is_solid: impl Fn(f32, f32) -> bool) -> Vec<[Vec3; 3]> {
    const SIZE_M: f32 = 0.002;
    let mut triangles = Vec::new();
    for row in 0..100 {
        for column in -40..40 {
            let at = |right: f32, up: f32| {
                let (x, y) = (column as f32 + right, row as f32 + up);
                Vec3::new(x * SIZE_M, 1.0 + y * SIZE_M, z_m)
            };
            let middle = at(0.5, 0.5);
            if is_solid(middle.x, middle.y) {
                triangles.push([at(0.0, 0.0), at(1.0, 0.0), at(1.0, 1.0)]);
                triangles.push([at(0.0, 0.0), at(1.0, 1.0), at(0.0, 1.0)]);
            }
        }
    }
    triangles
}

#[test]
fn a_face_without_expressions_shows_its_landmarks_by_its_eyes() {
    const FACE: usize = 3;
    const COLLAR: usize = 5;
    let is_eye =
        |x_m: f32, y_m: f32| (0.034..0.066).contains(&x_m.abs()) && (1.095..1.125).contains(&y_m);
    // The eyeballs reach far behind the skin.
    let eyes = wall(-0.09, |_, y_m| (1.07..1.14).contains(&y_m));
    let skins = [
        (FACE, wall(-0.1, |x_m, y_m| !is_eye(x_m, y_m))),
        (COLLAR, wall(-0.11, |_, y_m| y_m < 1.06)),
    ];
    let (found, skin) = find_visible_eyes(&eyes, &skins).unwrap();
    assert_eq!(skin, FACE);

    let mut points = face_points();
    for point in &mut points {
        (point.blink_m, point.mouth_open_m) = (Vec3::ZERO, Vec3::ZERO);
    }
    let expected = FaceLandmarks {
        lower_lid_height_m: 1.095,
        ..LANDMARKS
    };
    assert_landmarks(find_face_by_eyes(&points, &found).unwrap(), expected, 0.004);

    let covered = [(FACE, wall(-0.1, |_, _| true))];
    assert!(find_visible_eyes(&eyes, &covered).is_none());
    assert!(find_visible_eyes(&[], &skins).is_none());
}

#[test]
fn a_face_that_cannot_get_a_shade_is_refused_with_the_reason() {
    let swapped = FaceLandmarks {
        mouth_height_m: LANDMARKS.eye_height_m,
        ..LANDMARKS
    };
    for (landmarks, triangles, expected) in [
        (swapped, &face(1.0)[..], "from high to low"),
        (LANDMARKS, &[], "no part of the face"),
    ] {
        assert_fails(draw_face_shade(landmarks, triangles), expected);
    }
}

const STRANDS: u32 = 3;

/// Strands side by side that hang from one band and end in points. The map shows them as they are.
fn hair() -> Vec<[UvVertex; 3]> {
    const COLUMNS: u32 = 8;
    const ROWS: u32 = 16;
    const LENGTH_M: f32 = 0.2;
    let corner = |strand: u32, column: u32, row: u32| {
        let down = row as f32 / ROWS as f32;
        let from_middle = (column as f32 / COLUMNS as f32 - 0.5) * (1.0 - down);
        let uv = Vec2::new((strand as f32 + 0.5 + from_middle) / STRANDS as f32, down);
        UvVertex {
            position_m: Vec3::new(uv.x * LENGTH_M, 1.5 - uv.y * LENGTH_M, 0.0),
            uv,
        }
    };
    let mut triangles = Vec::new();
    for strand in 0..STRANDS {
        for column in 0..COLUMNS {
            for row in 0..ROWS {
                let (first, last) = (
                    corner(strand, column, row),
                    corner(strand, column + 1, row + 1),
                );
                triangles.push([first, corner(strand, column + 1, row), last]);
                triangles.push([first, last, corner(strand, column, row + 1)]);
            }
        }
    }
    triangles
}

#[test]
fn the_middle_and_the_tip_of_each_strand_of_hair_fall_into_shade_last() {
    let map = draw_hair_shade(&hair());
    let bias = |u: f32, down: f32| {
        let (x, y) = (u * map.width as f32, down * map.height as f32);
        texels_of(&map)[y as usize * map.width as usize + x as usize][1]
    };
    for strand in 0..STRANDS {
        let at = |across: f32| (strand as f32 + across) / STRANDS as f32;
        let middle = bias(at(0.5), 0.5);
        for side in [0.27, 0.73] {
            assert!(bias(at(side), 0.5) + 50 < middle, "{middle}");
        }
        assert!(bias(at(0.5), 0.1) < middle);
        assert!(middle < bias(at(0.5), 0.9));
    }
}

#[test]
fn hair_without_triangles_leaves_the_shade_as_it_is() {
    let map = draw_hair_shade(&[]);
    assert!(texels_of(&map).iter().all(|texel| texel[1] == 128));
}
