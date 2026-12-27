//! Draws the control map (`ToonControl`) of hair, so that the edge of the shade splits into pointed locks.

use std::f32::consts::TAU;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{Vec3, lerp, max};
use rand_mt::Mt;

use crate::texel_positions::{UvVertex, find_texel_positions, pad_islands};
use crate::texture::{DecodedImage, Pixels};

const MAP_SIZE: usize = 1024;
/// More would be narrower than a texel.
const MOST_LOCKS: usize = MAP_SIZE / 3;
const NEUTRAL_BIAS: f32 = 0.5;

/// Ridges side by side around a circle, each with its own width and height.
struct LockRing {
    edges: Vec<f32>,
    heights: Vec<f32>,
}

impl LockRing {
    fn new(lock_count: usize, seed: u32) -> Self {
        let mut random = Mt::new(seed);
        let mut draw = |low: f32, high: f32| {
            let ratio = (random.next_u32() >> 8) as f32 / (1 << 24) as f32;
            lerp(low, high, ratio)
        };
        let mut ring = Self {
            edges: Vec::with_capacity(lock_count),
            heights: Vec::with_capacity(lock_count),
        };
        for lock in 0..lock_count {
            ring.edges
                .push((lock as f32 + draw(0.0, 0.6)) / lock_count as f32);
            ring.heights.push(draw(0.35, 1.0));
        }
        ring
    }

    /// From 0 between two locks to the lock's height in its middle.
    fn height_at(&self, around_ratio: f32) -> f32 {
        let count = self.edges.len();
        let next = self.edges.partition_point(|&edge| edge <= around_ratio);
        let lock = (next + count - 1) % count;
        let from = self.edges[lock] - if next == 0 { 1.0 } else { 0.0 };
        let to = self.edges[next % count] + if next == count { 1.0 } else { 0.0 };
        let across = (around_ratio - from) / (to - from);
        (1.0 - (2.0 * across - 1.0).abs()) * self.heights[lock]
    }
}

/// The shade bias of the map makes the middle of each lock fall into shade later than its sides. The locks hang around
/// the head.
pub fn draw_hair_shade(lock_count: u32, triangles: &[[UvVertex; 3]]) -> Result<DecodedImage> {
    const WIDE_SHARE: f32 = 0.65;
    const FULL_BELOW_CROWN_M: f32 = 0.09;
    const STRENGTH: f32 = 0.5;
    let lock_count = lock_count as usize;
    if triangles.is_empty() || lock_count == 0 {
        bail!("hair needs triangles and at least one lock");
    }
    if lock_count > MOST_LOCKS {
        bail!("hair can have {MOST_LOCKS} locks at most");
    }
    let vertices = triangles.as_flattened();
    let mut middle_m = Vec3::ZERO;
    let mut crown_m = f32::MIN;
    for vertex in vertices {
        middle_m += vertex.position_m / vertices.len() as f32;
        crown_m = max(crown_m, vertex.position_m.y);
    }

    let wide = LockRing::new(lock_count, 1);
    let fine = LockRing::new(lock_count * 3, 2);
    let height_at = |position_m: Vec3| {
        let from_middle_m = position_m - middle_m;
        let around_ratio = from_middle_m.x.atan2(from_middle_m.z) / TAU + 0.5;
        lerp(
            fine.height_at(around_ratio),
            wide.height_at(around_ratio),
            WIDE_SHARE,
        )
    };
    let positions_m = find_texel_positions(triangles, MAP_SIZE);
    let heights: Vec<Option<f32>> = positions_m
        .iter()
        .map(|position_m| position_m.map(height_at))
        .collect();
    let mut sum = 0.0;
    let mut used_count = 0;
    for height in heights.iter().flatten() {
        sum += height;
        used_count += 1;
    }
    let mean = sum / used_count.max(1) as f32;
    let bias_at = |(position_m, height): (&Option<Vec3>, &Option<f32>)| {
        // The locks meet at the crown.
        let fade = ((crown_m - (*position_m)?.y) / FULL_BELOW_CROWN_M).clamp(0.0, 1.0);
        Some(NEUTRAL_BIAS + ((*height)? - mean) * fade * STRENGTH)
    };
    let biases = positions_m.iter().zip(&heights).map(bias_at).collect();
    let texels = pad_islands(biases, MAP_SIZE, NEUTRAL_BIAS)
        .into_iter()
        .flat_map(|bias| {
            // Outside these the material reads the bias as always in shade or always lit.
            [255, (bias.clamp(0.1, 0.9) * 255.0).round() as u8, 128, 255]
        });
    Ok(DecodedImage {
        width: MAP_SIZE as u32,
        height: MAP_SIZE as u32,
        pixels: Pixels::Rgba8(texels.collect()),
    })
}
