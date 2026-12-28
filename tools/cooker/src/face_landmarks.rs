//! Finds the features of a face by what its expressions move: the lids close when it blinks, and the lips part when it
//! says A.

use plana_core::math::Vec3;

/// Where an upright face carries its features, as heights in the model.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct FaceLandmarks {
    pub eye_height_m: f32,
    /// From the middle of the face to the middle of an eye.
    pub eye_side_m: f32,
    pub eye_half_width_m: f32,
    pub lower_lid_height_m: f32,
    pub nose_tip_height_m: f32,
    pub mouth_height_m: f32,
    pub chin_height_m: f32,
}

/// A vertex of the skin of the face and how far the expressions move it.
#[derive(Clone, Copy, Debug, Default)]
pub struct FacePoint {
    pub position_m: Vec3,
    pub normal: Vec3,
    pub blink_m: Vec3,
    pub mouth_open_m: Vec3,
}

/// How many points both expressions move, at most: high for the skin of the face, low for lashes and teeth.
pub fn count_moved_points(points: &[FacePoint]) -> usize {
    const MOVED_M: f32 = 1e-4;
    let count = |offset_m: fn(&FacePoint) -> Vec3| {
        let moved = points
            .iter()
            .filter(|point| offset_m(point).length() > MOVED_M);
        moved.count()
    };
    count(|point| point.blink_m).min(count(|point| point.mouth_open_m))
}

fn forward_m(point: &FacePoint) -> f32 {
    point.position_m.dot(Vec3::NEG_Z)
}

fn lowest(values: impl Iterator<Item = f32>) -> Option<f32> {
    values.min_by(f32::total_cmp)
}

fn highest(values: impl Iterator<Item = f32>) -> Option<f32> {
    values.max_by(f32::total_cmp)
}

/// None when the expressions do not show a whole face.
pub fn find_face_landmarks(points: &[FacePoint]) -> Option<FaceLandmarks> {
    let deepest_blink_m = lowest(points.iter().map(|point| point.blink_m.y))?;
    let lid = || {
        let points = points.iter();
        points.filter(|point| point.blink_m.y < 0.5 * deepest_blink_m)
    };
    let open_m = highest(lid().map(|point| point.position_m.y))?;
    let lower_lid_height_m = lowest(lid().map(|point| point.position_m.y + point.blink_m.y))?;
    let eye_height_m = f32::midpoint(open_m, lower_lid_height_m);
    let from_middle = || lid().map(|point| point.position_m.x).filter(|&x| x > 0.0);
    let (inner_m, outer_m) = (lowest(from_middle())?, highest(from_middle())?);
    let eye_side_m = f32::midpoint(inner_m, outer_m);

    // Nothing of the neck and of a body in the same material.
    let middle: Vec<&FacePoint> = points
        .iter()
        .filter(|point| {
            let below_eye_m = eye_height_m - point.position_m.y;
            point.position_m.x.abs() < 0.1 * eye_side_m
                && (0.0..3.2 * eye_side_m).contains(&below_eye_m)
        })
        .collect();
    let foremost_m = highest(middle.iter().map(|point| forward_m(point)))?;
    let in_front = |distance_m: f32| {
        let middle = middle.iter().copied();
        middle.filter(move |point| forward_m(point) > foremost_m - distance_m)
    };

    let widest_open_m = lowest(middle.iter().map(|point| point.mouth_open_m.y))?;
    let lower_lip = in_front(0.7 * eye_side_m).filter(|point| {
        point.mouth_open_m.y < 0.5 * widest_open_m && point.normal.dot(Vec3::NEG_Z) > 0.3
    });
    let mouth_height_m = highest(lower_lip.map(|point| point.position_m.y))?;
    let mouth_to_eye_m = eye_height_m - mouth_height_m;

    let nose = middle
        .iter()
        .filter(|point| point.position_m.y > mouth_height_m + 0.2 * mouth_to_eye_m)
        .max_by(|a, b| forward_m(a).total_cmp(&forward_m(b)))?;
    // The chin turns from forward to down.
    let chin = in_front(1.1 * eye_side_m)
        .filter(|point| point.position_m.y < mouth_height_m - 0.25 * mouth_to_eye_m)
        .filter(|point| -point.normal.y > point.normal.dot(Vec3::NEG_Z));
    Some(FaceLandmarks {
        eye_height_m,
        eye_side_m,
        eye_half_width_m: (outer_m - inner_m) / 2.0,
        lower_lid_height_m,
        nose_tip_height_m: nose.position_m.y,
        mouth_height_m,
        chin_height_m: highest(chin.map(|point| point.position_m.y))?,
    })
}
