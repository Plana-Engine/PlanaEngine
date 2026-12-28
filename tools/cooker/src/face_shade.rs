//! Draws the face shadow map (`FaceSdf`): how far round the light can go from the front before each point falls into
//! shade, toward the character's left in red and toward the right in alpha. The shade shapes that an artist would draw
//! for each light angle are stored for one average anime face and fitted to the landmarks. The way from one shape to the
//! next is a distance field between their outlines.

use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{FloatExt, Vec2, Vec3};
use rayon::prelude::*;

use crate::face_landmarks::FaceLandmarks;
use crate::texel_positions::{UvVertex, find_texel_positions, pad_islands};
use crate::texture::{DecodedImage, Pixels};

/// Enough for shades with soft corners.
const MAP_SIZE: usize = 256;

// The average face, in its own millimeters: x toward the light from the middle, y up from the tip of the nose.
const AVERAGE_HALF_WIDTH: f32 = 60.0;
const AVERAGE_EYE_SIDE: f32 = 37.5;
const AVERAGE_EYE_HEIGHT: f32 = 28.0;
const AVERAGE_MOUTH_HEIGHT: f32 = -22.0;
const AVERAGE_CHIN_HEIGHT: f32 = -52.0;

/// Hairline, forehead, brow, eye, cheek, nose tip, nostril, lips, under the lip, chin, neck.
const EDGE_HEIGHTS: [f32; 11] = [
    113.0, 83.0, 48.0, 28.0, 11.0, 0.0, -11.0, -22.0, -33.0, -45.0, -67.0,
];

struct ShadeShape {
    light_deg: f32,
    /// The x of the edge of the shade at each of the `EDGE_HEIGHTS`.
    edge: [f32; 11],
    /// How large the light under the far eye and the shade beside the nose are: 1 is the full size, 0 is none.
    cheek_light: f32,
    nose_shade: f32,
}

const fn shape(light_deg: f32, edge: [f32; 11], cheek_light: f32, nose_shade: f32) -> ShadeShape {
    ShadeShape {
        light_deg,
        edge,
        cheek_light,
        nose_shade,
    }
}

#[rustfmt::skip]
const SHADE_SHAPES: [ShadeShape; 14] = [
    shape(20.0, [-90.0; 11], 0.0, 0.0),
    shape(30.0, [-84.0, -82.0, -80.0, -82.0, -82.0, -80.0, -74.0, -66.0, -56.0, -46.0, -36.0], 0.0, 0.45),
    shape(45.0, [-57.0, -54.0, -51.0, -54.0, -56.0, -53.0, -47.0, -40.0, -33.0, -25.0, -18.0], 0.0, 0.85),
    shape(60.0, [-44.0, -41.0, -37.0, -39.0, -47.0, -46.0, -38.0, -31.0, -26.0, -20.0, -14.0], 1.0, 1.0),
    shape(67.0, [-39.0, -35.0, -29.0, -27.0, -22.0, -29.0, -27.0, -23.0, -19.0, -15.0, -10.0], 1.0, 0.92),
    shape(71.0, [-35.0, -31.0, -23.0, -19.0, -13.0, -8.0, -10.0, -17.0, -14.0, -11.0, -7.0], 0.95, 0.85),
    shape(78.0, [-28.0, -23.0, -14.0, -12.0, -7.0, -1.5, -4.0, -12.0, -9.0, -7.0, -3.0], 0.84, 0.0),
    shape(86.0, [-19.0, -13.0, -5.0, -5.0, -3.0, 1.5, -2.0, -6.0, -3.0, -2.0, 1.0], 0.66, 0.0),
    shape(98.0, [-4.0, 2.0, 10.0, 6.0, 3.0, 6.0, 2.0, -1.0, 4.0, 2.0, 5.0], 0.12, 0.0),
    shape(108.0, [10.0, 16.0, 23.0, 17.0, 14.0, 15.0, 11.0, 7.5, 11.0, 8.0, 10.0], 0.0, 0.0),
    shape(122.0, [26.0, 33.0, 40.0, 35.0, 32.0, 29.0, 24.0, 20.0, 19.0, 14.0, 14.0], 0.0, 0.0),
    shape(137.0, [44.0, 48.0, 52.0, 47.0, 41.0, 37.0, 33.0, 31.0, 27.0, 20.0, 18.0], 0.0, 0.0),
    shape(152.0, [60.0, 64.0, 68.0, 64.0, 57.0, 51.0, 46.0, 41.0, 35.0, 26.0, 23.0], 0.0, 0.0),
    shape(168.0, [100.0; 11], 0.0, 0.0),
];

/// Above zero on the lit side of the edge of the shade, which is a smooth curve through its points.
fn distance_from_edge(edge: &[f32; 11], point: Vec2) -> f32 {
    let slope = |index: usize| {
        let (above, below) = (index.saturating_sub(1), (index + 1).min(edge.len() - 1));
        (edge[below] - edge[above]) / (EDGE_HEIGHTS[below] - EDGE_HEIGHTS[above])
    };
    let height = point.y.clamp(EDGE_HEIGHTS[10], EDGE_HEIGHTS[0]);
    let upper = EDGE_HEIGHTS[1..10]
        .iter()
        .take_while(|&&edge_height| height < edge_height)
        .count();
    let span = EDGE_HEIGHTS[upper + 1] - EDGE_HEIGHTS[upper];
    let t = (height - EDGE_HEIGHTS[upper]) / span;
    let t2 = t * t;
    let t3 = t2 * t;
    let x = (2.0 * t3 - 3.0 * t2 + 1.0) * edge[upper]
        + (t3 - 2.0 * t2 + t) * span * slope(upper)
        + (3.0 * t2 - 2.0 * t3) * edge[upper + 1]
        + (t3 - t2) * span * slope(upper + 1);
    let lean = slope(upper).lerp(slope(upper + 1), t);
    (point.x - x) / (1.0 + lean * lean).sqrt()
}

/// Above zero inside.
fn distance_inside(polygon: &[Vec2], point: Vec2) -> f32 {
    let mut nearest = f32::MAX;
    let mut is_inside = false;
    for (index, &from) in polygon.iter().enumerate() {
        let side = polygon[(index + 1) % polygon.len()] - from;
        let offset = point - from;
        let along = (offset.dot(side) / side.dot(side)).clamp(0.0, 1.0);
        nearest = nearest.min((offset - side * along).length());
        let crosses = (from.y > point.y) != (from.y + side.y > point.y);
        if crosses && point.x < from.x + side.x * (point.y - from.y) / side.y {
            is_inside = !is_inside;
        }
    }
    if is_inside { nearest } else { -nearest }
}

/// A triangle with round corners that grows and shrinks about one point.
struct RoundTriangle {
    corners: [Vec2; 3],
    corner_radius: f32,
    grows_from: Vec2,
}

impl RoundTriangle {
    /// Under the far eye, as wide as the eye. The tip leans toward the nose, and the outer corner hangs.
    fn cheek_light(eye_half_width: f32, lower_lid_height: f32) -> Self {
        const BELOW_LID: f32 = 3.0;
        let width = 1.9 * eye_half_width;
        let top_middle = Vec2::new(1.0 - AVERAGE_EYE_SIDE, lower_lid_height - BELOW_LID);
        let at = |right: f32, up: f32| top_middle + Vec2::new(right, up) * width;
        Self {
            corners: [at(-0.5, -0.1), at(0.5, 0.0), at(0.12, -0.66)],
            corner_radius: 3.0,
            grows_from: at(0.08, -0.22),
        }
    }

    fn nose_shade() -> Self {
        Self {
            corners: [
                Vec2::new(0.5, 5.0),
                Vec2::new(-7.0, -8.6),
                Vec2::new(0.5, -10.6),
            ],
            corner_radius: 1.3,
            grows_from: Vec2::new(0.0, -9.5),
        }
    }

    /// Above zero inside.
    fn distance_inside(&self, size: f32, point: Vec2) -> f32 {
        // The triangle between the middles of the round corners, grown by their radius.
        let middles = [0, 1, 2].map(|index| {
            let corner = self.corners[index];
            let [before, after] =
                [2, 1].map(|step| (self.corners[(index + step) % 3] - corner).normalize());
            let sine_of_half = ((1.0 - before.dot(after)) / 2.0).sqrt();
            let middle =
                corner + (before + after).normalize() * (self.corner_radius / sine_of_half);
            self.grows_from + (middle - self.grows_from) * size
        });
        distance_inside(&middles, point) + self.corner_radius * size
    }
}

/// For each point of the average face the light angle at which it falls into shade.
struct ShadeLimits {
    /// Row by row from `LOWEST` up.
    limits_deg: Vec<f32>,
}

impl ShadeLimits {
    const LOWEST: Vec2 = Vec2::new(-130.0, -80.0);
    const COLUMNS: usize = 521;
    const ROWS: usize = 421;
    const POINTS_PER_MM: f32 = 2.0;

    fn new(cheek_light: &RoundTriangle) -> Self {
        let nose_shade = RoundTriangle::nose_shade();
        let light_at = |shape: &ShadeShape, point: Vec2| {
            let mut light = distance_from_edge(&shape.edge, point);
            if shape.nose_shade > 0.0 {
                light = light.min(-nose_shade.distance_inside(shape.nose_shade, point));
            }
            if shape.cheek_light > 0.0 {
                light = light.max(cheek_light.distance_inside(shape.cheek_light, point));
            }
            light
        };
        let limit_deg = |index: usize| {
            let steps = Vec2::new(
                (index % Self::COLUMNS) as f32,
                (index / Self::COLUMNS) as f32,
            );
            let point = Self::LOWEST + steps / Self::POINTS_PER_MM;
            let mut light_before = 0.0;
            let mut deg_before = SHADE_SHAPES[0].light_deg;
            for shape in &SHADE_SHAPES {
                let light = light_at(shape, point);
                if light <= 0.0 {
                    let ratio = light_before / (light_before - light + 1e-4);
                    return deg_before.lerp(shape.light_deg, ratio);
                }
                (light_before, deg_before) = (light, shape.light_deg);
            }
            deg_before
        };
        let limits_deg = (0..Self::COLUMNS * Self::ROWS)
            .into_par_iter()
            .map(limit_deg)
            .collect();
        let mut limits = Self { limits_deg };
        limits.round_off();
        limits
    }

    /// Rounds the corners where two shapes meet, and lets each shape flow into the next.
    fn round_off(&mut self) {
        const REACH: isize = 8;
        const SPREAD: f32 = 2.6;
        let shares = (-REACH..=REACH).map(|step| (-0.5 * (step as f32 / SPREAD).powi(2)).exp());
        let sum: f32 = shares.clone().sum();
        let shares: Vec<f32> = shares.map(|share| share / sum).collect();
        for (stride, count) in [(1, Self::COLUMNS), (Self::COLUMNS, Self::ROWS)] {
            let before = std::mem::take(&mut self.limits_deg);
            let smooth = |index: usize| {
                let at = index / stride % count;
                let first = index - at * stride;
                let read = |step: usize| {
                    let from = (at + step).saturating_sub(REACH as usize).min(count - 1);
                    before[first + from * stride]
                };
                shares
                    .iter()
                    .enumerate()
                    .map(|(step, share)| share * read(step))
                    .sum::<f32>()
            };
            self.limits_deg = (0..before.len()).into_par_iter().map(smooth).collect();
        }
    }

    fn limit_deg_at(&self, point: Vec2) -> f32 {
        let last = Vec2::new((Self::COLUMNS - 1) as f32, (Self::ROWS - 1) as f32);
        let place = ((point - Self::LOWEST) * Self::POINTS_PER_MM).clamp(Vec2::ZERO, last);
        let (column, row) = (place.x as usize, place.y as usize);
        let read = |column: usize, row: usize| {
            self.limits_deg[row.min(Self::ROWS - 1) * Self::COLUMNS + column.min(Self::COLUMNS - 1)]
        };
        let in_row = |row: usize| read(column, row).lerp(read(column + 1, row), place.x.fract());
        in_row(row).lerp(in_row(row + 1), place.y.fract())
    }
}

/// Moves a point of the model's face to the same feature of the average face.
struct FaceFit {
    landmarks: FaceLandmarks,
    half_width_m: f32,
    nose_forward_m: f32,
}

impl FaceFit {
    /// None when no part of the face lies at the height of the nose.
    fn new(landmarks: FaceLandmarks, positions_m: &[Option<Vec3>]) -> Option<Self> {
        let eye_to_nose_m = landmarks.eye_height_m - landmarks.nose_tip_height_m;
        let from_nose_m = |position_m: &Vec3| position_m.y - landmarks.nose_tip_height_m;
        let nose_forward_m = positions_m
            .iter()
            .flatten()
            .filter(|position_m| from_nose_m(position_m).abs() < eye_to_nose_m * 0.25)
            .map(|position_m| position_m.dot(Vec3::NEG_Z))
            .reduce(f32::max)?;
        Some(Self {
            landmarks,
            half_width_m: landmarks.eye_side_m * AVERAGE_HALF_WIDTH / AVERAGE_EYE_SIDE,
            nose_forward_m,
        })
    }

    fn to_average_face(&self, position_m: Vec3) -> Vec2 {
        // The side of the head goes on past what the front view shows.
        const CHEEK_BEHIND_NOSE: f32 = 37.0;
        let scale = AVERAGE_HALF_WIDTH / self.half_width_m;
        let toward_light = -position_m.dot(Vec3::X) * scale;
        let behind_nose = (self.nose_forward_m - position_m.dot(Vec3::NEG_Z)) * scale;
        let around_side = (behind_nose - CHEEK_BEHIND_NOSE).max(0.0)
            * ((toward_light.abs() - 40.0) / 12.0).clamp(0.0, 1.0);
        Vec2::new(
            toward_light + around_side.copysign(toward_light),
            self.to_average_height(position_m.y),
        )
    }

    fn to_average_height(&self, height_m: f32) -> f32 {
        let face = &self.landmarks;
        let from_nose_m = height_m - face.nose_tip_height_m;
        if from_nose_m >= 0.0 {
            return from_nose_m * AVERAGE_EYE_HEIGHT / (face.eye_height_m - face.nose_tip_height_m);
        }
        let mouth_m = face.mouth_height_m - face.nose_tip_height_m;
        if from_nose_m >= mouth_m {
            return from_nose_m * AVERAGE_MOUTH_HEIGHT / mouth_m;
        }
        AVERAGE_MOUTH_HEIGHT
            + (height_m - face.mouth_height_m) * (AVERAGE_CHIN_HEIGHT - AVERAGE_MOUTH_HEIGHT)
                / (face.chin_height_m - face.mouth_height_m)
    }
}

pub fn draw_face_shade(
    landmarks: FaceLandmarks,
    triangles: &[[UvVertex; 3]],
) -> Result<DecodedImage> {
    let is_face = landmarks.eye_side_m > 0.0
        && landmarks.eye_height_m > landmarks.nose_tip_height_m
        && landmarks.nose_tip_height_m > landmarks.mouth_height_m
        && landmarks.mouth_height_m > landmarks.chin_height_m;
    if !is_face {
        bail!("eye, nose tip, mouth and chin must follow from high to low: {landmarks:?}");
    }
    let positions_m = find_texel_positions(triangles, MAP_SIZE);
    let Some(fit) = FaceFit::new(landmarks, &positions_m) else {
        bail!("no part of the face lies at the given heights");
    };

    let limits = ShadeLimits::new(&RoundTriangle::cheek_light(
        landmarks.eye_half_width_m * AVERAGE_HALF_WIDTH / fit.half_width_m,
        fit.to_average_height(landmarks.lower_lid_height_m),
    ));
    let draw_side = |side: f32| {
        let value_at = |position_m: Vec3| {
            let Vec2 { x, y } = fit.to_average_face(position_m);
            let limit_deg = limits.limit_deg_at(Vec2::new(x * side, y));
            0.5 - 0.5 * limit_deg.to_radians().cos()
        };
        let values = positions_m.iter();
        let values = values.map(|position_m| position_m.map(value_at)).collect();
        pad_islands(values, MAP_SIZE, 0.5)
    };
    // In 8 bits the edge of the shade climbs from texel to texel in steps that show from close by.
    let texels = draw_side(1.0)
        .into_iter()
        .zip(draw_side(-1.0))
        .flat_map(|(left, right)| [left, 0.0, 0.0, right]);
    Ok(DecodedImage {
        width: MAP_SIZE as u32,
        height: MAP_SIZE as u32,
        pixels: Pixels::Rgba32F(texels.collect()),
    })
}

/// Makes a map that was painted for light from the character's left, on UVs that mirror about u = 0.5, one for both
/// sides.
pub fn mirror_painted_shade(map: &mut DecodedImage) {
    let Pixels::Rgba8(bytes) = &mut map.pixels else {
        return;
    };
    let texels = bytes.as_chunks_mut::<4>().0;
    for row in texels.chunks_exact_mut(map.width as usize) {
        for x in 0..row.len() {
            row[x][3] = row[row.len() - 1 - x][0];
        }
    }
}
