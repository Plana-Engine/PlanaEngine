//! Draws the control map (`ToonControl`) of hair, so that the edge of the shade splits into pointed strands.

use std::cmp::Reverse;
use std::collections::{BinaryHeap, HashMap};
use std::hash::Hash;

use plana_core::math::{FloatExt, Vec3};
use rand_mt::Mt;

use crate::texel_positions::{UvVertex, pad_islands, visit_texels};
use crate::texture::{DecodedImage, Pixels};

const MAP_SIZE: usize = 1024;
const NEUTRAL_BIAS: f32 = 0.5;
/// How far a strand has to stick out of the hair around it.
const SHORTEST_STRAND_M: f32 = 0.03;

/// The surface of the hair: its points, and the edges between them with their lengths.
struct Surface {
    corners: Vec<[usize; 3]>,
    positions_m: Vec<Vec3>,
    neighbors: Vec<Vec<(usize, f32)>>,
}

impl Surface {
    fn new(triangles: &[[UvVertex; 3]]) -> Self {
        let mut positions_m = Vec::new();
        // Where the artist cut the map, one strand ends and the next begins, even if both touch.
        let corners = number_points(triangles, |vertex| {
            (
                (vertex.position_m * 1e4).round().as_ivec3(),
                (vertex.uv * 1e4).round().as_ivec2(),
            )
        });
        for (vertex, &point) in triangles.as_flattened().iter().zip(corners.as_flattened()) {
            if point == positions_m.len() {
                positions_m.push(vertex.position_m);
            }
        }
        let mut neighbors = vec![Vec::new(); positions_m.len()];
        for &[a, b, c] in &corners {
            for (from, to) in [(a, b), (b, c), (c, a), (b, a), (c, b), (a, c)] {
                neighbors[from].push((to, positions_m[from].distance(positions_m[to])));
            }
        }
        Self {
            corners,
            positions_m,
            neighbors,
        }
    }

    /// The way along the surface from one point to each other; infinite to another piece.
    fn distances_from(&self, start: usize) -> Vec<f32> {
        let mut distances_m = vec![f32::INFINITY; self.positions_m.len()];
        distances_m[start] = 0.0;
        // Distances are never negative, and the bits of such numbers have the same order as the numbers.
        let mut open = BinaryHeap::from([Reverse((0_u32, start))]);
        while let Some(Reverse((bits, point))) = open.pop() {
            let distance_m = f32::from_bits(bits);
            if distance_m > distances_m[point] {
                continue;
            }
            for &(next, length_m) in &self.neighbors[point] {
                let way_m = distance_m + length_m;
                if way_m < distances_m[next] {
                    distances_m[next] = way_m;
                    open.push(Reverse((way_m.to_bits(), next)));
                }
            }
        }
        distances_m
    }

    /// The points that lie farther from the root than all the hair around them.
    fn find_tips(&self, from_root_m: &[f32]) -> Vec<usize> {
        let mut order: Vec<usize> = (0..from_root_m.len())
            .filter(|&point| from_root_m[point].is_finite())
            .collect();
        order.sort_by(|&a, &b| from_root_m[b].total_cmp(&from_root_m[a]));
        let mut groups = Groups::new(from_root_m.len());
        let mut is_reached = vec![false; from_root_m.len()];
        // The first point of a group is its farthest one, and `join` keeps the first group's number.
        let mut tips = vec![order[0]];
        for &point in &order {
            is_reached[point] = true;
            for &(next, _) in &self.neighbors[point] {
                if !is_reached[next] {
                    continue;
                }
                let (a, b) = (groups.find(point), groups.find(next));
                if a == b {
                    continue;
                }
                let (far, near) = if from_root_m[a] >= from_root_m[b] {
                    (a, b)
                } else {
                    (b, a)
                };
                if from_root_m[near] - from_root_m[point] > SHORTEST_STRAND_M {
                    tips.push(near);
                }
                groups.join(far, near);
            }
        }
        tips
    }
}

struct Groups(Vec<usize>);

impl Groups {
    fn new(count: usize) -> Self {
        Self((0..count).collect())
    }

    fn find(&mut self, mut item: usize) -> usize {
        while self.0[item] != item {
            self.0[item] = self.0[self.0[item]];
            item = self.0[item];
        }
        item
    }

    fn join(&mut self, first: usize, second: usize) {
        let (first, second) = (self.find(first), self.find(second));
        self.0[second] = first;
    }
}

/// Numbers the corners from 0 in their order; corners with the same key share a number.
fn number_points<K: Eq + Hash>(
    triangles: &[[UvVertex; 3]],
    key_of: impl Fn(&UvVertex) -> K,
) -> Vec<[usize; 3]> {
    let mut numbers = HashMap::new();
    triangles
        .iter()
        .map(|corners| {
            corners.map(|corner| {
                let next = numbers.len();
                *numbers.entry(key_of(&corner)).or_insert(next)
            })
        })
        .collect()
}

/// The triangles of each part that hangs together.
fn split_parts(corners: &[[usize; 3]]) -> Vec<Vec<usize>> {
    let point_count = corners
        .as_flattened()
        .iter()
        .max()
        .map_or(0, |last| last + 1);
    let mut groups = Groups::new(point_count);
    for &[a, b, c] in corners {
        groups.join(a, b);
        groups.join(a, c);
    }
    let mut parts: Vec<Vec<usize>> = Vec::new();
    let mut part_of_group = HashMap::new();
    for (triangle, corners) in corners.iter().enumerate() {
        let part = *part_of_group
            .entry(groups.find(corners[0]))
            .or_insert(parts.len());
        if part == parts.len() {
            parts.push(Vec::new());
        }
        parts[part].push(triangle);
    }
    parts
}

struct StrandTexel {
    at: usize,
    strand: usize,
    to_tip_m: f32,
    from_root_m: f32,
}

/// How many texels away the nearest edge of its strand is, for each texel of an island.
fn find_edge_distances(texels: &[StrandTexel]) -> Vec<f32> {
    const NONE: usize = usize::MAX;
    const DIAGONAL: f32 = std::f32::consts::SQRT_2;
    let mut strands = vec![NONE; MAP_SIZE * MAP_SIZE];
    let mut distances = vec![0.0_f32; MAP_SIZE * MAP_SIZE];
    for texel in texels {
        strands[texel.at] = texel.strand;
        distances[texel.at] = f32::INFINITY;
    }
    let steps = [
        (-1, 0, 1.0),
        (0, -1, 1.0),
        (-1, -1, DIAGONAL),
        (1, -1, DIAGONAL),
    ];
    let mut order: Vec<usize> = texels.iter().map(|texel| texel.at).collect();
    order.sort_unstable();
    order.dedup();
    for direction in [1, -1] {
        for &at in &order {
            let (x, y) = ((at % MAP_SIZE) as isize, (at / MAP_SIZE) as isize);
            for (right, down, length) in steps {
                let (x, y) = (x + right * direction, y + down * direction);
                let range = 0..MAP_SIZE as isize;
                let beside = if range.contains(&x) && range.contains(&y) {
                    let next = y as usize * MAP_SIZE + x as usize;
                    if strands[next] == strands[at] {
                        distances[next]
                    } else {
                        0.0
                    }
                } else {
                    0.0
                };
                distances[at] = distances[at].min(beside + length);
            }
        }
        order.reverse();
    }
    texels.iter().map(|texel| distances[texel.at]).collect()
}

/// The shade bias of the map makes the middle of each strand fall into shade later than its sides.
pub fn draw_hair_shade(triangles: &[[UvVertex; 3]]) -> DecodedImage {
    const LEVEL_M: f32 = 0.01;
    let mut random = Mt::new(1);
    let surface = Surface::new(triangles);
    // The sum of what the strands on a texel ask for, and their number: strands may share a place on the map.
    let mut sums = vec![(0.0_f32, 0_u32); MAP_SIZE * MAP_SIZE];
    for island in split_parts(&surface.corners) {
        let root = island
            .iter()
            .flat_map(|&triangle| surface.corners[triangle])
            .max_by(|&a, &b| {
                surface.positions_m[a]
                    .y
                    .total_cmp(&surface.positions_m[b].y)
            })
            .unwrap_or(0);
        let from_root_m = surface.distances_from(root);
        let tips = surface.find_tips(&from_root_m);
        let to_tips_m: Vec<Vec<f32>> = tips
            .iter()
            .map(|&tip| surface.distances_from(tip))
            .collect();
        let heights: Vec<f32> = tips
            .iter()
            .map(|_| {
                let ratio = (random.next_u32() >> 8) as f32 / (1 << 24) as f32;
                0.55_f32.lerp(1.0, ratio)
            })
            .collect();
        let mut texels = Vec::new();
        for triangle in island {
            let points = surface.corners[triangle];
            let uvs = triangles[triangle].map(|corner| corner.uv);
            visit_texels(uvs, MAP_SIZE, |at, shares| {
                let mix = |values: &[f32]| shares.dot(points.map(|point| values[point]).into());
                let nearest = to_tips_m
                    .iter()
                    .map(|to_tip_m| mix(to_tip_m))
                    .enumerate()
                    .min_by(|a, b| a.1.total_cmp(&b.1));
                if let Some((strand, to_tip_m)) = nearest {
                    texels.push(StrandTexel {
                        at,
                        strand,
                        to_tip_m,
                        from_root_m: mix(&from_root_m),
                    });
                }
            });
        }
        let edge_distances = find_edge_distances(&texels);
        // Half the width of each strand at each level above its tip.
        let mut half_widths: HashMap<(usize, usize), f32> = HashMap::new();
        for (texel, &distance) in texels.iter().zip(&edge_distances) {
            let level = (texel.to_tip_m / LEVEL_M) as usize;
            let half_width = half_widths.entry((texel.strand, level)).or_default();
            *half_width = half_width.max(distance);
        }
        for (texel, &distance) in texels.iter().zip(&edge_distances) {
            let level = (texel.to_tip_m / LEVEL_M - 0.5).max(0.0);
            let width_at = |level: usize| half_widths.get(&(texel.strand, level)).copied();
            let low = width_at(level as usize).or(width_at(level as usize + 1));
            let high = width_at(level as usize + 1).or(low);
            let half_width = low.unwrap_or(1.0).lerp(high.unwrap_or(1.0), level.fract());
            let across = (distance / half_width).min(1.0);
            // From the root to the tip.
            let along = texel.from_root_m / (texel.from_root_m + texel.to_tip_m).max(1e-3);
            let sum = &mut sums[texel.at];
            sum.0 += -0.45 + 0.6 * across.sqrt() * heights[texel.strand] + 0.3 * along;
            sum.1 += 1;
        }
    }
    let biases = sums
        .into_iter()
        .map(|(sum, count)| (count > 0).then_some(NEUTRAL_BIAS + sum / count as f32))
        .collect();
    let texels = pad_islands(biases, MAP_SIZE, NEUTRAL_BIAS)
        .into_iter()
        .flat_map(|bias| {
            // Outside these the material reads the bias as always in shade or always lit.
            [255, (bias.clamp(0.1, 0.9) * 255.0).round() as u8, 128, 255]
        });
    DecodedImage {
        width: MAP_SIZE as u32,
        height: MAP_SIZE as u32,
        pixels: Pixels::Rgba8(texels.collect()),
    }
}
