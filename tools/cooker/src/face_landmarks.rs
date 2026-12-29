//! Finds the features of a face by its shape: the eyes where they are visible from the front, the nose and the chin in
//! its profile.

use std::collections::BTreeMap;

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
    pub nose_tip_forward_m: f32,
    pub mouth_height_m: f32,
    pub chin_height_m: f32,
}

/// A vertex of the skin of the face.
#[derive(Clone, Copy, Debug, Default)]
pub struct FacePoint {
    pub position_m: Vec3,
    pub normal: Vec3,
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

#[derive(Clone, Copy, Debug)]
pub struct Eyes {
    pub height_m: f32,
    pub side_m: f32,
    pub half_width_m: f32,
    pub lower_lid_height_m: f32,
}

impl Eyes {
    fn depth_below(&self, height_m: f32) -> f32 {
        (self.height_m - height_m) / self.side_m
    }
}

/// None when the profile under the eyes shows no nose or no chin.
pub fn find_face_landmarks(points: &[FacePoint], eyes: &Eyes) -> Option<FaceLandmarks> {
    // From the chin to the tip of the nose, on toon faces of several makers.
    const MOUTH_ABOVE_CHIN: f32 = 0.56;

    // Without the neck and a body in the same material.
    let profile = || {
        let points = points.iter();
        points.filter(|point| {
            point.position_m.x.abs() < 0.1 * eyes.side_m
                && (0.0..3.2).contains(&eyes.depth_below(point.position_m.y))
        })
    };
    let nose = profile()
        .filter(|point| (0.4..1.35).contains(&eyes.depth_below(point.position_m.y)))
        .max_by(|a, b| forward_m(a).total_cmp(&forward_m(b)))?;
    let foremost_m = highest(profile().map(forward_m))?;
    // The chin turns from forward to down, as the lower lip does above it.
    let chin = profile().filter(|point| {
        eyes.depth_below(point.position_m.y) > 1.9
            && forward_m(point) > foremost_m - 1.1 * eyes.side_m
            && -point.normal.y > point.normal.dot(Vec3::NEG_Z)
    });
    let nose_tip_height_m = nose.position_m.y;
    let chin_height_m = highest(chin.map(|point| point.position_m.y))?;
    Some(FaceLandmarks {
        eye_height_m: eyes.height_m,
        eye_side_m: eyes.side_m,
        eye_half_width_m: eyes.half_width_m,
        lower_lid_height_m: eyes.lower_lid_height_m,
        nose_tip_height_m,
        nose_tip_forward_m: forward_m(nose),
        mouth_height_m: chin_height_m + MOUTH_ABOVE_CHIN * (nose_tip_height_m - chin_height_m),
        chin_height_m,
    })
}

/// A material and its triangles.
pub type Surface = (usize, Vec<[Vec3; 3]>);

/// Finds the eyes where they are visible from the front, and the skin around them.
pub fn find_visible_eyes(eyes: &[[Vec3; 3]], skins: &[Surface]) -> Option<(Eyes, usize)> {
    const CELL_M: f32 = 0.0005;

    let corners = || eyes.iter().flatten();
    let low_m = corners().copied().reduce(Vec3::min)?;
    let high_m = corners().copied().reduce(Vec3::max)?;
    let width_m = high_m.x - low_m.x;
    // Eyes of one character, not of a crowd or a wall of them.
    if !(0.02..0.5).contains(&width_m) || high_m.y - low_m.y > width_m {
        return None;
    }
    let from_m = low_m - Vec3::new(0.5, 0.5, 0.0) * width_m;
    let to_m = high_m + Vec3::new(0.5, 0.0, 0.0) * width_m;
    let cells = |length_m: f32| (length_m / CELL_M) as usize + 1;
    let (columns, rows) = (cells(to_m.x - from_m.x), cells(to_m.y - from_m.y));

    /// None is an eye.
    type Seen = Option<usize>;
    let mut foremost: Vec<Option<(f32, Seen)>> = vec![None; columns * rows];
    let skins = skins.iter().flat_map(|(material, triangles)| {
        triangles.iter().map(|corners| (corners, Some(*material)))
    });
    for (corners, seen) in eyes.iter().map(|corners| (corners, None)).chain(skins) {
        let [a, b, c] = corners.map(|corner| (corner - from_m) / CELL_M);
        let area = (b - a).truncate().perp_dot((c - a).truncate());
        let (low, high) = (a.min(b).min(c), a.max(b).max(c));
        if area == 0.0 || high.x < 0.0 || high.y < 0.0 {
            continue;
        }
        for row in low.y.max(0.0) as usize..rows.min(high.y as usize + 1) {
            for column in low.x.max(0.0) as usize..columns.min(high.x as usize + 1) {
                let to_b = Vec3::new(column as f32, row as f32, 0.0) - a;
                let share_b = to_b.truncate().perp_dot((c - a).truncate()) / area;
                let share_c = (b - a).truncate().perp_dot(to_b.truncate()) / area;
                if share_b < 0.0 || share_c < 0.0 || share_b + share_c > 1.0 {
                    continue;
                }
                let forward = -(a.z + share_b * (b.z - a.z) + share_c * (c.z - a.z));
                let cell = &mut foremost[row * columns + column];
                if cell.is_none_or(|(before, _)| forward > before) {
                    *cell = Some((forward, seen));
                }
            }
        }
    }

    let seen = || {
        let cells = foremost.iter().enumerate();
        cells.filter_map(|(cell, seen)| {
            let place = Vec3::new((cell % columns) as f32, (cell / columns) as f32, 0.0);
            seen.map(|(_, seen)| (from_m + place * CELL_M, seen))
        })
    };
    let eye = || seen().filter(|(place_m, seen)| seen.is_none() && place_m.x > 0.0);
    let inner_m = lowest(eye().map(|(place_m, _)| place_m.x))?;
    let outer_m = highest(eye().map(|(place_m, _)| place_m.x))?;
    let lower_lid_height_m = lowest(eye().map(|(place_m, _)| place_m.y))?;
    let side_m = f32::midpoint(inner_m, outer_m);
    let mut cheek_cells: BTreeMap<usize, usize> = BTreeMap::new();
    for (place_m, seen) in seen() {
        if let Some(material) = seen
            && place_m.x.abs() < 1.5 * side_m
            // Not down to a collar or a scarf.
            && (0.0..0.8 * side_m).contains(&(lower_lid_height_m - place_m.y))
        {
            *cheek_cells.entry(material).or_default() += 1;
        }
    }
    let (skin, _) = cheek_cells.into_iter().max_by_key(|&(_, cells)| cells)?;
    let eyes = Eyes {
        // Not from the upper lid: some faces have their eyes half closed.
        height_m: lower_lid_height_m + 0.5 * side_m,
        side_m,
        half_width_m: (outer_m - inner_m) / 2.0,
        lower_lid_height_m,
    };
    Some((eyes, skin))
}
