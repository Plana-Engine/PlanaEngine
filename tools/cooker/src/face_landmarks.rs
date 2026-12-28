//! Finds the features of a face by what its expressions move: the lids close when it blinks, and the lips part when it
//! says A. A face without them shows where its eyes are visible from the front, and has its mouth where most have it.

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

#[derive(Clone, Copy, Debug)]
pub struct Eyes {
    pub height_m: f32,
    pub side_m: f32,
    pub half_width_m: f32,
    pub lower_lid_height_m: f32,
}

impl Eyes {
    fn find_by_blink(points: &[FacePoint]) -> Option<Self> {
        let deepest_blink_m = lowest(points.iter().map(|point| point.blink_m.y))?;
        let lid = || {
            let points = points.iter();
            points.filter(|point| point.blink_m.y < 0.5 * deepest_blink_m)
        };
        let open_m = highest(lid().map(|point| point.position_m.y))?;
        let lower_lid_height_m = lowest(lid().map(|point| point.position_m.y + point.blink_m.y))?;
        let from_middle = || lid().map(|point| point.position_m.x).filter(|&x| x > 0.0);
        let (inner_m, outer_m) = (lowest(from_middle())?, highest(from_middle())?);
        Some(Self {
            height_m: f32::midpoint(open_m, lower_lid_height_m),
            side_m: f32::midpoint(inner_m, outer_m),
            half_width_m: (outer_m - inner_m) / 2.0,
            lower_lid_height_m,
        })
    }

    fn depth_below(&self, height_m: f32) -> f32 {
        (self.height_m - height_m) / self.side_m
    }
}

/// The points near the middle of the face, without the neck and a body in the same material.
fn find_profile<'a>(points: &'a [FacePoint], eyes: &Eyes) -> Vec<&'a FacePoint> {
    let points = points.iter();
    let in_profile = points.filter(|point| {
        point.position_m.x.abs() < 0.1 * eyes.side_m
            && (0.0..3.2).contains(&eyes.depth_below(point.position_m.y))
    });
    in_profile.collect()
}

fn find_opening_mouth(profile: &[&FacePoint], eyes: &Eyes) -> Option<f32> {
    let foremost_m = highest(profile.iter().map(|point| forward_m(point)))?;
    let widest_open_m = lowest(profile.iter().map(|point| point.mouth_open_m.y))?;
    let lower_lip = profile.iter().filter(|point| {
        point.mouth_open_m.y < 0.5 * widest_open_m
            && forward_m(point) > foremost_m - 0.7 * eyes.side_m
            && point.normal.dot(Vec3::NEG_Z) > 0.3
    });
    highest(lower_lip.map(|point| point.position_m.y))
}

fn measure_face(
    profile: &[&FacePoint],
    eyes: &Eyes,
    mouth_height_m: Option<f32>,
) -> Option<FaceLandmarks> {
    // From the tip of the nose to the chin, on toon faces of several makers.
    const MOUTH_ABOVE_CHIN: f32 = 0.56;

    let nose = profile
        .iter()
        .filter(|point| (0.4..1.35).contains(&eyes.depth_below(point.position_m.y)))
        .max_by(|a, b| forward_m(a).total_cmp(&forward_m(b)))?;
    let foremost_m = highest(profile.iter().map(|point| forward_m(point)))?;
    // The chin turns from forward to down, as the lower lip does above it.
    let chin = profile.iter().filter(|point| {
        eyes.depth_below(point.position_m.y) > 1.9
            && forward_m(point) > foremost_m - 1.1 * eyes.side_m
            && -point.normal.y > point.normal.dot(Vec3::NEG_Z)
    });
    let nose_tip_height_m = nose.position_m.y;
    let chin_height_m = highest(chin.map(|point| point.position_m.y))?;
    let typical_mouth_height_m =
        chin_height_m + MOUTH_ABOVE_CHIN * (nose_tip_height_m - chin_height_m);
    Some(FaceLandmarks {
        eye_height_m: eyes.height_m,
        eye_side_m: eyes.side_m,
        eye_half_width_m: eyes.half_width_m,
        lower_lid_height_m: eyes.lower_lid_height_m,
        nose_tip_height_m,
        mouth_height_m: mouth_height_m.unwrap_or(typical_mouth_height_m),
        chin_height_m,
    })
}

/// None when the expressions do not show a whole face.
pub fn find_face_by_expressions(points: &[FacePoint]) -> Option<FaceLandmarks> {
    let eyes = Eyes::find_by_blink(points)?;
    let profile = find_profile(points, &eyes);
    measure_face(&profile, &eyes, Some(find_opening_mouth(&profile, &eyes)?))
}

pub fn find_face_by_eyes(points: &[FacePoint], eyes: &Eyes) -> Option<FaceLandmarks> {
    measure_face(&find_profile(points, eyes), eyes, None)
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
