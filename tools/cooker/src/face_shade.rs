//! Draws the face shadow map (`FaceSdf`): how far round the light can go from the front before each point falls into
//! shade, toward the character's left in red and toward the right in alpha. The shade shapes that an artist would draw
//! for each light angle are stored for one average anime face and fitted to the landmarks.

use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{Vec2, Vec3, lerp, max, min};

use crate::face_landmarks::FaceLandmarks;
use crate::texel_positions::{UvVertex, find_texel_positions, pad_islands};
use crate::texture::{DecodedImage, Pixels};

const MAP_SIZE: usize = 512;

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

/// The light that stays on the far cheek under the eye: the lid on top and a rounded tip below.
struct CheekLight {
    top_height: f32,
    half_width: f32,
    length: f32,
}

struct ShadeShape {
    light_deg: f32,
    /// The x of the edge of the shade at each of the `EDGE_HEIGHTS`.
    edge: [f32; 11],
    cheek: Option<CheekLight>,
    nose_shade: Option<[Vec2; 3]>,
}

const fn shape(light_deg: f32, edge: [f32; 11]) -> ShadeShape {
    ShadeShape {
        light_deg,
        edge,
        cheek: None,
        nose_shade: None,
    }
}

impl ShadeShape {
    const fn with_cheek(mut self, top_height: f32, half_width: f32, length: f32) -> Self {
        self.cheek = Some(CheekLight {
            top_height,
            half_width,
            length,
        });
        self
    }

    const fn with_nose_shade(mut self, [a, b, c]: [[f32; 2]; 3]) -> Self {
        self.nose_shade = Some([
            Vec2::new(a[0], a[1]),
            Vec2::new(b[0], b[1]),
            Vec2::new(c[0], c[1]),
        ]);
        self
    }
}

#[rustfmt::skip]
const SHADE_SHAPES: [ShadeShape; 12] = [
    shape(20.0, [-90.0; 11]),
    shape(30.0, [-84.0, -82.0, -80.0, -82.0, -82.0, -80.0, -74.0, -66.0, -56.0, -46.0, -36.0])
        .with_nose_shade([[0.0, -5.0], [-2.0, -8.0], [0.0, -9.0]]),
    shape(45.0, [-54.0, -51.0, -48.0, -52.0, -54.0, -51.0, -46.0, -40.0, -33.0, -25.0, -18.0])
        .with_nose_shade([[0.0, -2.5], [-3.8, -8.7], [0.0, -10.0]]),
    shape(60.0, [-43.0, -39.0, -34.0, -34.0, -33.0, -30.0, -32.0, -39.0, -31.0, -21.0, -14.0])
        .with_cheek(14.5, 21.0, 38.0)
        .with_nose_shade([[0.0, 3.0], [-6.5, -8.6], [-1.0, -10.7]]),
    shape(73.0, [-36.0, -31.0, -22.0, -17.0, -11.0, -5.0, -10.0, -18.0, -12.0, -9.0, -5.0])
        .with_cheek(13.0, 17.0, 30.0),
    shape(86.0, [-20.0, -14.0, -5.0, -5.0, -3.0, 1.5, -3.0, -8.0, -3.0, -3.0, 1.0])
        .with_cheek(11.5, 13.0, 21.0),
    shape(98.0, [-4.0, 2.0, 10.0, 6.0, 3.0, 6.0, 2.0, -1.0, 5.0, 2.0, 5.0])
        .with_cheek(9.0, 7.0, 9.0),
    shape(108.0, [10.0, 16.0, 23.0, 17.0, 14.0, 15.0, 11.0, 7.5, 12.0, 8.0, 10.0]),
    shape(122.0, [26.0, 33.0, 40.0, 35.0, 32.0, 29.0, 24.0, 20.0, 19.0, 14.0, 14.0]),
    shape(137.0, [44.0, 48.0, 52.0, 47.0, 41.0, 37.0, 33.0, 31.0, 27.0, 20.0, 18.0]),
    shape(152.0, [60.0, 64.0, 68.0, 64.0, 57.0, 51.0, 46.0, 41.0, 35.0, 26.0, 23.0]),
    shape(168.0, [100.0; 11]),
];

/// Above zero on the lit side of the edge of the shade, which is a smooth curve through its points.
fn distance_from_edge(edge: &[f32; 11], point: Vec2) -> f32 {
    let slope = |index: usize| {
        let (above, below) = (index.saturating_sub(1), min(index + 1, edge.len() - 1));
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
    let lean = lerp(slope(upper), slope(upper + 1), t);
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
        nearest = min(nearest, (offset - side * along).length());
        let crosses = (from.y > point.y) != (from.y + side.y > point.y);
        if crosses && point.x < from.x + side.x * (point.y - from.y) / side.y {
            is_inside = !is_inside;
        }
    }
    if is_inside { nearest } else { -nearest }
}

impl CheekLight {
    fn outline(&self) -> Vec<Vec2> {
        const STEPS: usize = 12;
        const EYE_MIDDLE: f32 = -30.0;
        const LID_DIP: f32 = 2.2;
        let at = |right: f32, height: f32| Vec2::new(EYE_MIDDLE + self.half_width * right, height);
        let tip = Vec2::new(
            EYE_MIDDLE - self.half_width * 0.12,
            self.top_height - self.length,
        );
        let (outer, inner) = (at(-1.0, self.top_height), at(1.0, self.top_height));
        let bend_height = self.top_height - self.length * 0.62;
        let curves = [
            (outer, at(0.0, self.top_height - 2.0 * LID_DIP), inner),
            (inner, at(0.42, bend_height), tip),
            (tip, at(-0.78, bend_height), outer),
        ];
        let point = |(from, bend, to): (Vec2, Vec2, Vec2), t: f32| {
            from * (1.0 - t) * (1.0 - t) + bend * 2.0 * t * (1.0 - t) + to * t * t
        };
        curves
            .into_iter()
            .flat_map(|curve| (0..STEPS).map(move |step| point(curve, step as f32 / STEPS as f32)))
            .collect()
    }
}

struct AverageFaceShade {
    /// Of each shade shape; empty without a cheek light.
    cheek_outlines: [Vec<Vec2>; 12],
}

impl AverageFaceShade {
    fn new() -> Self {
        Self {
            cheek_outlines: SHADE_SHAPES
                .each_ref()
                .map(|shape| shape.cheek.as_ref().map_or(Vec::new(), CheekLight::outline)),
        }
    }

    /// Above zero where the shape leaves light.
    fn light_at(&self, index: usize, point: Vec2) -> f32 {
        let shape = &SHADE_SHAPES[index];
        let mut light = distance_from_edge(&shape.edge, point);
        if let Some(nose_shade) = &shape.nose_shade {
            light = min(light, -distance_inside(nose_shade, point));
        }
        if shape.cheek.is_some() {
            light = max(light, distance_inside(&self.cheek_outlines[index], point));
        }
        light
    }

    /// The light angle at which the point falls into shade.
    fn limit_deg_at(&self, point: Vec2) -> f32 {
        let mut before = self.light_at(0, point);
        for index in 1..SHADE_SHAPES.len() {
            let light = self.light_at(index, point);
            if light <= 0.0 {
                let before = max(before, 0.0);
                let ratio = before / (before - light + 1e-4);
                let [from, to] = [index - 1, index].map(|index| SHADE_SHAPES[index].light_deg);
                return lerp(from, to, ratio);
            }
            before = light;
        }
        SHADE_SHAPES[SHADE_SHAPES.len() - 1].light_deg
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
            .map(|position_m| position_m.dot(Vec3::FORWARD))
            .reduce(max)?;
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
        let toward_light = -position_m.dot(Vec3::RIGHT) * scale;
        let behind_nose = (self.nose_forward_m - position_m.dot(Vec3::FORWARD)) * scale;
        let around_side = max(behind_nose - CHEEK_BEHIND_NOSE, 0.0)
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

    let shade = AverageFaceShade::new();
    let draw_side = |side: f32| {
        let value_at = |position_m: Vec3| {
            let Vec2 { x, y } = fit.to_average_face(position_m);
            let limit_deg = shade.limit_deg_at(Vec2::new(x * side, y));
            0.5 - 0.5 * limit_deg.to_radians().cos()
        };
        let values = positions_m.iter();
        let values = values.map(|position_m| position_m.map(value_at)).collect();
        pad_islands(values, MAP_SIZE, 0.5)
    };
    let to_byte = |value: f32| (value * 255.0).round() as u8;
    let texels = draw_side(1.0)
        .into_iter()
        .zip(draw_side(-1.0))
        .flat_map(|(left, right)| [to_byte(left), 0, 0, to_byte(right)]);
    Ok(DecodedImage {
        width: MAP_SIZE as u32,
        height: MAP_SIZE as u32,
        pixels: Pixels::Rgba8(texels.collect()),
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
