//! Turns the ground into triangles, as few as keep its form, and shares them out among tiles without a gap.

use std::collections::{BTreeMap, HashMap};

use meshoptimizer::{SIMPLIFY_ERROR_ABSOLUTE, SIMPLIFY_LOCK_BORDER};
use plana_core::error::Result;
use plana_core::math::{Vec2, Vec3};
use rayon::prelude::*;

use super::heights::{Heights, unpack_weights};
use super::volume::{GroundVertex, Volume};
use crate::mesh::not_optimized;

/// Cells that are simplified together.
const BLOCK_CELLS: u32 = 128;
/// A tile is half as long as a cell of a streamed level, or a quarter and so on, so that it has at most so many cells
/// along a side.
const MOST_TILE_CELLS: f32 = 128.0;
const LONGEST_TILE_M: f32 = 64.0;
/// How far the ground may move, as a share of the size of a cell.
const ALLOWED_ERROR_CELLS: f32 = 0.02;

#[derive(Clone, Debug, Default)]
pub struct GroundMesh {
    pub vertices: Vec<GroundVertex>,
    pub triangles: Vec<[u32; 3]>,
}

impl GroundMesh {
    /// `vertex_of` gives the vertex that a number in `triangles` stands for.
    fn gather(triangles: &[[u32; 3]], vertex_of: impl Fn(u32) -> GroundVertex) -> Numbered {
        let mut known: HashMap<u32, u32> = HashMap::new();
        let mut gathered = Numbered::default();
        for corners in triangles {
            gathered.mesh.triangles.push(corners.map(|id| {
                *known.entry(id).or_insert_with(|| {
                    gathered.ids.push(id);
                    gathered.mesh.vertices.push(vertex_of(id));
                    gathered.ids.len() as u32 - 1
                })
            }));
        }
        gathered
    }

    /// As few triangles as keep the ground and the look of it. Its rim stays as it is.
    fn simplify(&mut self, allowed_m: f32) -> Result<()> {
        // What a normal that turns by a right angle and one layer in place of another count, in allowed errors.
        const NORMAL_ERRORS: f32 = 8.0;
        const LAYER_ERRORS: f32 = 8.0;
        let normal_weight = NORMAL_ERRORS * allowed_m * std::f32::consts::FRAC_1_SQRT_2;
        let layer_weight = LAYER_ERRORS * allowed_m * std::f32::consts::FRAC_1_SQRT_2;
        let weights = [
            normal_weight,
            normal_weight,
            normal_weight,
            layer_weight,
            layer_weight,
            layer_weight,
            layer_weight,
        ];
        let positions: Vec<[f32; 3]> = (self.vertices.iter())
            .map(|vertex| vertex.position.to_array())
            .collect();
        let attributes = self.vertices.iter().flat_map(|vertex| {
            let layers = vertex.layer_weights.to_array();
            vertex.normal.to_array().into_iter().chain(layers)
        });
        let attributes: Vec<f32> = attributes.collect();
        let indices = self.triangles.as_flattened();
        let mut simplified = vec![0; indices.len()];
        let count = meshoptimizer::simplify_with_attributes(
            &mut simplified,
            indices,
            indices.len(),
            positions.as_flattened(),
            positions.len(),
            size_of::<[f32; 3]>(),
            &attributes,
            weights.len() * size_of::<f32>(),
            &weights,
            weights.len(),
            None,
            0,
            allowed_m,
            SIMPLIFY_ERROR_ABSOLUTE | SIMPLIFY_LOCK_BORDER,
            None,
        )
        .map_err(not_optimized)?;
        simplified.truncate(count);
        self.triangles = simplified.as_chunks::<3>().0.to_vec();
        Ok(())
    }
}

/// A part of the ground, and what each of its vertices is called in the whole.
#[derive(Default)]
struct Numbered {
    mesh: GroundMesh,
    ids: Vec<u32>,
}

/// The triangles of a cell without a volume, and with the vertices that the volumes beside it have on its edges.
fn cut_cell(heights: &Heights, volume: &Volume, [x, z]: [u32; 2], out: &mut Vec<[u32; 3]>) {
    let id = |corner: [u32; 2]| heights.index_of(corner) as u32;
    let (lowest, highest) = ([x, z], [x + 1, z + 1]);
    let (near, far) = ([x, z + 1], [x + 1, z]);
    for corners in [[lowest, near, highest], [highest, far, lowest]] {
        // The first two edges are edges of the cell, the third cuts it.
        let [a, b, c] = corners;
        let first = volume.on_edge(a, b, heights);
        let second = volume.on_edge(b, c, heights);
        let mut last = id(a);
        for vertex in first.iter().copied().chain([id(b)]) {
            out.push([last, vertex, id(c)]);
            last = vertex;
        }
        if second.is_empty() {
            continue;
        }
        // The last triangle has all of the second edge.
        let Some([from, corner, _]) = out.pop() else {
            continue;
        };
        last = corner;
        for vertex in second.iter().copied().chain([id(c)]) {
            out.push([from, last, vertex]);
            last = vertex;
        }
    }
}

/// Simplifies each group of triangles alone and puts them together again. A second time with other groups removes what
/// the rims of the first ones kept.
fn simplify_groups(
    groups: Vec<Vec<[u32; 3]>>,
    vertex_of: impl Fn(u32) -> GroundVertex + Sync,
    allowed_m: f32,
) -> Result<GroundMesh> {
    let simplified = groups.into_par_iter().map(|triangles| {
        let mut gathered = GroundMesh::gather(&triangles, &vertex_of);
        gathered.mesh.simplify(allowed_m)?;
        Ok(gathered)
    });
    let simplified: Vec<Numbered> = simplified.collect::<Result<_>>()?;
    let triangles = simplified.iter().flat_map(|part| {
        let corners = part.mesh.triangles.iter();
        corners.map(|corners| corners.map(|corner| part.ids[corner as usize]))
    });
    let triangles: Vec<[u32; 3]> = triangles.collect();
    Ok(GroundMesh::gather(&triangles, vertex_of).mesh)
}

fn middle_of(mesh: &GroundMesh, corners: [u32; 3]) -> Vec3 {
    corners
        .map(|corner| mesh.vertices[corner as usize].position)
        .into_iter()
        .sum::<Vec3>()
        / 3.0
}

fn group_by<K: Ord>(mesh: &GroundMesh, group_of: impl Fn(Vec3) -> K) -> BTreeMap<K, Vec<[u32; 3]>> {
    let mut groups: BTreeMap<K, Vec<[u32; 3]>> = BTreeMap::new();
    for &corners in &mesh.triangles {
        let group = group_of(middle_of(mesh, corners));
        groups.entry(group).or_default().push(corners);
    }
    groups
}

/// The whole ground, its caves too.
pub fn make_ground(heights: &Heights, volume: &Volume) -> Result<GroundMesh> {
    let corner_count = heights.of_corners_m.len() as u32;
    let [columns, rows] = heights.corner_counts;
    let vertex_of = |id: u32| {
        if id >= corner_count {
            return volume.vertices[(id - corner_count) as usize];
        }
        let corner = [id % columns, id / columns];
        let xz = heights.corner_xz_m(corner);
        GroundVertex {
            position: Vec3::new(xz.x, heights.height_m(corner), xz.y),
            normal: heights.corner_normal(corner),
            layer_weights: unpack_weights(heights.layer_weights_rgba8[id as usize]),
        }
    };
    let blocks = |cells: u32| (0..cells).step_by(BLOCK_CELLS as usize);
    let blocks: Vec<_> = blocks(rows - 1)
        .flat_map(|z| blocks(columns - 1).map(move |x| [x, z]))
        .collect();
    let groups = blocks.into_par_iter().map(|[first_x, first_z]| {
        let mut triangles = Vec::new();
        for z in first_z..(first_z + BLOCK_CELLS).min(rows - 1) {
            for x in first_x..(first_x + BLOCK_CELLS).min(columns - 1) {
                match volume.cells.get(&heights.index_of([x, z])) {
                    Some(own) => triangles.extend(own),
                    None => cut_cell(heights, volume, [x, z], &mut triangles),
                }
            }
        }
        triangles
    });
    let allowed_m = ALLOWED_ERROR_CELLS * heights.cell_size_m;
    let once = simplify_groups(groups.collect(), vertex_of, allowed_m)?;
    let block_m = BLOCK_CELLS as f32 * heights.cell_size_m;
    let shifted = group_by(&once, |middle| {
        let xz = Vec2::new(middle.x, middle.z) + heights.half_size_m();
        let [x, z] = (xz / block_m + 0.5).floor().to_array();
        [x as i32, z as i32]
    });
    let vertex_of = |id: u32| once.vertices[id as usize];
    simplify_groups(shifted.into_values().collect(), vertex_of, allowed_m)
}

pub fn tile_size_m(cell_size_m: f32) -> f32 {
    let mut tile_m = LONGEST_TILE_M;
    while tile_m > MOST_TILE_CELLS * cell_size_m {
        tile_m *= 0.5;
    }
    tile_m
}

/// Counted from the origin of the terrain.
pub fn tile_of(position: Vec3, tile_m: f32) -> [i32; 2] {
    [position.x, position.z].map(|at| (at / tile_m).floor() as i32)
}

/// The tiles share the vertices along their edges, so that nothing falls or looks through between them.
pub fn split_into_tiles(ground: &GroundMesh, tile_m: f32) -> BTreeMap<[i32; 2], GroundMesh> {
    let tiles = group_by(ground, |middle| tile_of(middle, tile_m));
    let vertex_of = |id: u32| ground.vertices[id as usize];
    let tiles = tiles.into_iter();
    tiles
        .map(|(tile, triangles)| (tile, GroundMesh::gather(&triangles, vertex_of).mesh))
        .collect()
}
