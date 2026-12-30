//! The heights of the ground around the camera, for the snow that lies on it.

use std::collections::BTreeMap;
use std::sync::Arc;

use plana_core::math::{DVec2, WorldPosition};
use plana_render::scene::{ObjectShape, RenderScene, SceneObject};
use plana_render::soft_ground::{SNOW_SAMPLE_CELL_M, SnowGround};
use rayon::prelude::*;

use crate::ground::{GroundPiece, Grounds};

const SQUARE_SAMPLES: usize = 64;
const SQUARE_M: f64 = SQUARE_SAMPLES as f64 * SNOW_SAMPLE_CELL_M as f64;
const SQUARES_PER_SIDE: i64 = 6;
/// The drawn snow ends this far from the camera.
const REACH_M: f64 = 34.0;

struct Square {
    made_from: Vec<GroundPiece>,
    samples: Vec<[f32; 2]>,
}

impl Square {
    fn new(square: [i64; 2], made_from: Vec<GroundPiece>) -> Self {
        let corner = DVec2::new(square[0] as f64, square[1] as f64) * SQUARE_M;
        let places = (0..SQUARE_SAMPLES).flat_map(|z| (0..SQUARE_SAMPLES).map(move |x| (x, z)));
        let samples = places.map(|(x, z)| {
            let at = corner + DVec2::new(x as f64, z as f64) * f64::from(SNOW_SAMPLE_CELL_M);
            let tops = made_from.iter().filter_map(|piece| piece.top_at(at));
            let top = tops.max_by(|a, b| a.0.total_cmp(&b.0));
            top.map_or([0.0, -1.0], |(height_m, point)| {
                [height_m as f32, 1.0 - point.mud_share.clamp(0.0, 1.0)]
            })
        });
        Self {
            samples: samples.collect(),
            made_from,
        }
    }
}

/// Kept until the ground under them changes or the camera is far from them.
#[derive(Default)]
pub(crate) struct SnowSquares {
    squares: BTreeMap<[i64; 2], Square>,
    shown: Option<([i64; 2], u64, Option<SnowGround>)>,
}

impl SnowSquares {
    /// Lays snow with a depth on the ground around the camera.
    pub fn lay_snow(&mut self, grounds: &Grounds, scene: &mut RenderScene) {
        if scene.weather.snow_cover <= 0.0 || scene.weather.snow_depth_m <= 0.0 {
            *self = Self::default();
            return;
        }
        let camera = scene.camera.world_origin;
        let first = [camera.x, camera.z].map(|at| ((at - REACH_M) / SQUARE_M).floor() as i64);
        let is_shown = |(corner, revision, _): &([i64; 2], u64, _)| {
            *corner == first && *revision == grounds.revision()
        };
        if !self.shown.as_ref().is_some_and(is_shown) {
            let ground = self.gather(grounds, first);
            self.shown = Some((first, grounds.revision(), ground));
        }
        let Some((_, _, Some(ground))) = &self.shown else {
            return;
        };
        let under_camera = DVec2::new(camera.x, camera.z);
        let piece = grounds
            .pieces_over(under_camera - REACH_M, under_camera + REACH_M)
            .next();
        let Some(piece) = piece else {
            return;
        };
        scene.snow_ground = Some(ground.clone());
        scene.objects.push(SceneObject {
            cast_shadows: false,
            ..SceneObject::new(
                piece.entity.to_bits(),
                ObjectShape::Snow,
                ground.placement(),
            )
        });
    }

    fn gather(&mut self, grounds: &Grounds, first: [i64; 2]) -> Option<SnowGround> {
        let is_near = |[x, z]: &[i64; 2]| {
            [x - first[0], z - first[1]]
                .iter()
                .all(|step| (0..SQUARES_PER_SIDE).contains(step))
        };
        self.squares.retain(|square, _| is_near(square));
        let near = (0..SQUARES_PER_SIDE)
            .flat_map(|z| (0..SQUARES_PER_SIDE).map(move |x| [first[0] + x, first[1] + z]));
        let mut missing = Vec::new();
        for square in near {
            let low = DVec2::new(square[0] as f64, square[1] as f64) * SQUARE_M;
            let pieces = grounds.pieces_over(low, low + SQUARE_M).cloned();
            let pieces: Vec<GroundPiece> = pieces.collect();
            let known = self.squares.get(&square);
            if known.is_none_or(|known| known.made_from != pieces) {
                missing.push((square, pieces));
            }
        }
        let made = missing
            .into_par_iter()
            .map(|(square, pieces)| (square, Square::new(square, pieces)));
        self.squares.extend(made.collect::<Vec<_>>());

        let side = SQUARES_PER_SIDE as usize * SQUARE_SAMPLES;
        let mut samples = vec![[0.0; 2]; side * side];
        for ([x, z], square) in &self.squares {
            let left = (x - first[0]) as usize * SQUARE_SAMPLES;
            let top = (z - first[1]) as usize * SQUARE_SAMPLES;
            let lines = square.samples.as_chunks::<SQUARE_SAMPLES>().0.iter();
            for (row, line) in lines.enumerate() {
                let start = (top + row) * side + left;
                samples[start..start + SQUARE_SAMPLES].copy_from_slice(line);
            }
        }
        let on_ground = || samples.iter().filter(|[_, hold]| *hold >= 0.0);
        let heights = || on_ground().map(|[height_m, _]| *height_m);
        let (lowest_m, highest_m) = (heights().reduce(f32::min)?, heights().reduce(f32::max)?);
        let corner = first.map(|square| square as f64 * SQUARE_M);
        Some(SnowGround {
            corner: WorldPosition::new(corner[0], 0.0, corner[1]),
            samples_per_side: side as u32,
            samples: Arc::new(samples),
            lowest_m,
            highest_m,
        })
    }
}
