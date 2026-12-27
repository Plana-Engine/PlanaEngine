//! The foam of a settled river and the mesh it is drawn with.

use crate::format::{ExtraVertex, StaticVertex, WaterFlowCell, vertex_flag};
use crate::mesh::RawMesh;
use plana_asset::water_flow::WaterFlowMap;
use plana_core::math::{Vec2, Vec3, clamp, max, min, safe_normalize};

const GRAVITY_MPS2: f32 = 9.81;
// Energy a kilogram of water loses per second: below the first the surface stays closed, above the second it is white.
const FOAM_START_WATT_PER_KG: f32 = 0.6;
const FOAM_FULL_WATT_PER_KG: f32 = 3.0;
const FOAM_GROWTH_PER_SEC: f32 = 2.5;
const FOAM_LIFE_SEC: f32 = 1.6;
const LOSS_BLUR_M: f32 = 0.2;
const MAX_FOAM_SWEEPS: u32 = 400;
const FOAM_SWEEP_TOLERANCE: f32 = 1e-4;

const BANK_RINGS: u32 = 2; // cells the surface mesh reaches into the bank
const BANK_SINK_M: f32 = 0.02; // how far under the bank the mesh stays where the ground lies lower than the water
// Shallower water belongs to the bank: it creeps up the rocks, and a mesh that followed it would wrap them.
const THIN_FILM_M: f32 = 0.03;

#[derive(Clone, Copy)]
struct Grid {
    count_x: i64,
    count_z: i64,
}

impl Grid {
    fn of(map: &WaterFlowMap) -> Self {
        Self {
            count_x: i64::from(map.header.cell_count_x),
            count_z: i64::from(map.header.cell_count_z),
        }
    }
    fn has(self, x: i64, z: i64) -> bool {
        x >= 0 && z >= 0 && x < self.count_x && z < self.count_z
    }
    fn index_of(self, x: i64, z: i64) -> usize {
        (z * self.count_x + x) as usize
    }
    fn cells(self) -> impl Iterator<Item = (i64, i64)> {
        (0..self.count_z).flat_map(move |z| (0..self.count_x).map(move |x| (x, z)))
    }
}

fn find_wet(map: &WaterFlowMap, x: i64, z: i64) -> Option<&WaterFlowCell> {
    let grid = Grid::of(map);
    if !grid.has(x, z) {
        return None;
    }
    Some(&map.cells[grid.index_of(x, z)]).filter(|cell| cell.depth_m > 0.0)
}

fn energy_per_kg(cell: &WaterFlowCell) -> f32 {
    let speed_squared =
        cell.velocity_x_mps * cell.velocity_x_mps + cell.velocity_z_mps * cell.velocity_z_mps;
    GRAVITY_MPS2 * cell.surface_height_m + 0.5 * speed_squared
}

/// Per meter; one sided next to a bank.
fn energy_slope(
    cell: &WaterFlowCell,
    before: Option<&WaterFlowCell>,
    after: Option<&WaterFlowCell>,
    cell_size_m: f32,
) -> f32 {
    let steps = [before, after].iter().flatten().count() as f32;
    if steps == 0.0 {
        return 0.0;
    }
    let low = energy_per_kg(before.unwrap_or(cell));
    let high = energy_per_kg(after.unwrap_or(cell));
    (high - low) / (steps * cell_size_m)
}

fn measure_energy_loss(map: &WaterFlowMap) -> Vec<f32> {
    let size = map.header.cell_size_m;
    let loss_of = |(x, z)| {
        let Some(cell) = find_wet(map, x, z) else {
            return 0.0;
        };
        let slope_x = energy_slope(cell, find_wet(map, x - 1, z), find_wet(map, x + 1, z), size);
        let slope_z = energy_slope(cell, find_wet(map, x, z - 1), find_wet(map, x, z + 1), size);
        -(cell.velocity_x_mps * slope_x + cell.velocity_z_mps * slope_z)
    };
    Grid::of(map).cells().map(loss_of).collect()
}

fn blur(values: &mut [f32], map: &WaterFlowMap) {
    let grid = Grid::of(map);
    let before = values.to_vec();
    for (x, z) in grid.cells().filter(|&(x, z)| find_wet(map, x, z).is_some()) {
        let center = before[grid.index_of(x, z)];
        let mut sum = center;
        for (near_x, near_z) in [(x - 1, z), (x + 1, z), (x, z - 1), (x, z + 1)] {
            sum += if grid.has(near_x, near_z) {
                before[grid.index_of(near_x, near_z)]
            } else {
                center
            };
        }
        values[grid.index_of(x, z)] = sum / 5.0;
    }
}

/// The surface beside the water: the mean of the neighbors found so far, but under the ground where that lies lower.
fn extend_surface(map: &WaterFlowMap) -> Vec<Option<f32>> {
    let grid = Grid::of(map);
    let mut heights_m: Vec<Option<f32>> = map
        .cells
        .iter()
        .map(|cell| (cell.depth_m >= THIN_FILM_M).then_some(cell.surface_height_m))
        .collect();
    for _ in 0..BANK_RINGS {
        let before = heights_m.clone();
        for (x, z) in grid.cells() {
            let index = grid.index_of(x, z);
            if before[index].is_some() {
                continue;
            }
            let mut sum = 0.0;
            let mut count = 0.0;
            for near_z in z - 1..=z + 1 {
                for near_x in x - 1..=x + 1 {
                    if !grid.has(near_x, near_z) {
                        continue;
                    }
                    if let Some(height_m) = before[grid.index_of(near_x, near_z)] {
                        sum += height_m;
                        count += 1.0;
                    }
                }
            }
            if count > 0.0 {
                let ground_height_m = map.cells[index].surface_height_m - map.cells[index].depth_m;
                heights_m[index] = Some(min(sum / count, ground_height_m - BANK_SINK_M));
            }
        }
    }
    heights_m
}

#[derive(Default)]
struct SurfaceCorner {
    height_m: f32,
    velocity_xz_mps: Vec2,
    foam: f32,
}

/// The mean of the up to four cells that meet at the corner. Flow and foam come from the wet ones only.
fn meet_at_corner(
    map: &WaterFlowMap,
    heights_m: &[Option<f32>],
    corner_x: i64,
    corner_z: i64,
) -> SurfaceCorner {
    let grid = Grid::of(map);
    let mut corner = SurfaceCorner::default();
    let mut heights = 0.0;
    let mut wet = 0.0;
    for z in corner_z - 1..=corner_z {
        for x in corner_x - 1..=corner_x {
            if !grid.has(x, z) {
                continue;
            }
            let Some(height_m) = heights_m[grid.index_of(x, z)] else {
                continue;
            };
            corner.height_m += height_m;
            heights += 1.0;
            if let Some(cell) = find_wet(map, x, z) {
                corner.velocity_xz_mps += Vec2::new(cell.velocity_x_mps, cell.velocity_z_mps);
                corner.foam += cell.foam;
                wet += 1.0;
            }
        }
    }
    corner.height_m /= max(heights, 1.0);
    corner.velocity_xz_mps /= max(wet, 1.0);
    corner.foam /= max(wet, 1.0);
    corner
}

/// Fills in the foam of a settled river: white where the water loses energy in jumps and against rocks, then thinner
/// along the flow as the bubbles burst.
pub fn spread_foam(map: &mut WaterFlowMap) {
    let grid = Grid::of(map);
    let size = map.header.cell_size_m;
    let mut loss_watt_per_kg = measure_energy_loss(map);
    for _ in 0..max(1, (LOSS_BLUR_M / size) as u32) {
        blur(&mut loss_watt_per_kg, map);
    }

    // Steady upwind transport with growth and decay. The sweeps change direction so that each follows part of the flow.
    for sweep in 0..MAX_FOAM_SWEEPS {
        let mut largest_change = 0.0;
        for (column, row) in grid.cells() {
            let x = if sweep & 1 != 0 {
                grid.count_x - 1 - column
            } else {
                column
            };
            let z = if sweep & 2 != 0 {
                grid.count_z - 1 - row
            } else {
                row
            };
            let index = grid.index_of(x, z);
            let cell = map.cells[index];
            if cell.depth_m <= 0.0 {
                continue;
            }
            let from_x = find_wet(
                map,
                if cell.velocity_x_mps > 0.0 {
                    x - 1
                } else {
                    x + 1
                },
                z,
            );
            let from_z = find_wet(
                map,
                x,
                if cell.velocity_z_mps > 0.0 {
                    z - 1
                } else {
                    z + 1
                },
            );
            let rate_x = cell.velocity_x_mps.abs() / size;
            let rate_z = cell.velocity_z_mps.abs() / size;
            let strength = (loss_watt_per_kg[index] - FOAM_START_WATT_PER_KG)
                / (FOAM_FULL_WATT_PER_KG - FOAM_START_WATT_PER_KG);
            let growth = FOAM_GROWTH_PER_SEC * clamp(strength, 0.0, 1.0);
            let foam_of = |from: Option<&WaterFlowCell>| from.map_or(0.0, |cell| cell.foam);
            let arriving = rate_x * foam_of(from_x) + rate_z * foam_of(from_z);
            let foam = (growth + arriving) / (growth + rate_x + rate_z + 1.0 / FOAM_LIFE_SEC);
            largest_change = max(largest_change, (foam - cell.foam).abs());
            map.cells[index].foam = foam;
        }
        if largest_change < FOAM_SWEEP_TOLERANCE {
            return;
        }
    }
}

/// The mesh the river is drawn with. Uv0 is the ground plane in meters, Uv1 the velocity in m/s along +X and +Z, blue
/// of the vertex color the foam. It reaches a little into the banks, where the terrain hides its edge.
pub fn make_water_surface_mesh(map: &WaterFlowMap) -> RawMesh {
    let grid = Grid::of(map);
    let corners = Grid {
        count_x: grid.count_x + 1,
        count_z: grid.count_z + 1,
    };
    let heights_m = extend_surface(map);
    let mut mesh = RawMesh {
        vertex_flags: vertex_flag::HAS_EXTRA_STREAM
            | vertex_flag::HAS_COLOR0
            | vertex_flag::HAS_TEXTURE_COORDINATE1,
        ..RawMesh::default()
    };
    let mut vertex_of_corner = vec![None; (corners.count_x * corners.count_z) as usize];
    let mut vertex_at = |mesh: &mut RawMesh, x: i64, z: i64| -> u32 {
        *vertex_of_corner[corners.index_of(x, z)].get_or_insert_with(|| {
            let vertex = mesh.vertices.len() as u32;
            let corner = meet_at_corner(map, &heights_m, x, z);
            let position = [
                map.header.min_x_m + x as f32 * map.header.cell_size_m,
                corner.height_m,
                map.header.min_z_m + z as f32 * map.header.cell_size_m,
            ];
            mesh.vertices.push(StaticVertex {
                position,
                normal: [0.0; 3],
                uv0: [position[0], position[2]],
                ..StaticVertex::default()
            });
            let foam = (clamp(corner.foam, 0.0, 1.0) * 255.0).round() as u32;
            mesh.extra_vertices.push(ExtraVertex {
                color0_rgba8: 0xFF00_0000 | (foam << 16),
                uv1: corner.velocity_xz_mps.to_array(),
                ..ExtraVertex::default()
            });
            vertex
        })
    };
    for (x, z) in grid
        .cells()
        .filter(|&(x, z)| heights_m[grid.index_of(x, z)].is_some())
    {
        let quad = [(x, z), (x, z + 1), (x + 1, z + 1), (x + 1, z)]
            .map(|(x, z)| vertex_at(&mut mesh, x, z));
        mesh.indices
            .extend([quad[0], quad[1], quad[2], quad[0], quad[2], quad[3]]);
    }

    for face in mesh.indices.as_chunks::<3>().0 {
        let [a, b, c] =
            [0, 1, 2].map(|corner| Vec3::from(mesh.vertices[face[corner] as usize].position));
        let normal = (b - a).cross(c - a);
        for &vertex in face {
            for axis in 0..3 {
                mesh.vertices[vertex as usize].normal[axis] += normal[axis];
            }
        }
    }
    for vertex in &mut mesh.vertices {
        let normal = safe_normalize(Vec3::from(vertex.normal), Vec3::new(0.0, 1.0, 0.0));
        let tangent = Vec3::new(0.0, 0.0, -1.0).cross(normal).normalize();
        vertex.normal = normal.to_array();
        vertex.tangent = [tangent.x, tangent.y, tangent.z, 1.0];
    }
    mesh
}
