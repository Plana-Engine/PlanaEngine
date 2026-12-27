//! Baked river flow in the space of the terrain model it was cooked from.

use crate::format::{AssetKind, Container, WaterFlowCell, WaterFlowHeader, chunk};
use crate::metadata::all_finite;
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::math::{Vec2, Vec3};

/// Cells lie one after another along +X, then +Z.
#[derive(Clone, Debug, Default)]
pub struct WaterFlowMap {
    pub header: WaterFlowHeader,
    pub cells: Vec<WaterFlowCell>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct WaterFlowSample {
    pub surface_height_m: f32,
    pub depth_m: f32,
    pub velocity_xz_mps: Vec2,
    pub foam: f32,
}

/// Up to where a river wets its banks and what stands in it, in the space and the cells of its map.
#[derive(Clone, Debug)]
pub struct RiverBanks {
    /// Of the box around all cells, from the deepest ground to above the water.
    pub min_m: Vec3,
    pub max_m: Vec3,
    pub cell_count: [u32; 2],
    /// The surface of the water; beside it, a quarter meter lower for every meter away. -1 at the bottom of the box, 1
    /// at its top.
    pub wet_heights: Vec<f32>,
}

impl WaterFlowMap {
    pub fn read(bytes: &[u8]) -> Result<Self> {
        Self::read_cells(bytes).context("water flow map")
    }

    fn read_cells(bytes: &[u8]) -> Result<Self> {
        let container = Container::open(bytes, &[AssetKind::WaterFlow])?;
        let header: WaterFlowHeader = container.record(chunk::WATER_FLOW_HEADER)?;
        let cell_count = u64::from(header.cell_count_x) * u64::from(header.cell_count_z);
        let cells: Vec<WaterFlowCell> = container.array(chunk::WATER_FLOW_CELLS, cell_count)?;
        let is_usable = cell_count > 0
            && header.cell_size_m > 0.0
            && all_finite(&[header.cell_size_m, header.min_x_m, header.min_z_m]);
        if !is_usable || !all_finite(bytemuck::cast_slice(&cells)) {
            bail!("the cells do not match the header");
        }
        Ok(Self { header, cells })
    }

    fn cell_near(&self, x: i64, z: i64) -> &WaterFlowCell {
        let x = x.clamp(0, i64::from(self.header.cell_count_x) - 1) as usize;
        let z = z.clamp(0, i64::from(self.header.cell_count_z) - 1) as usize;
        &self.cells[z * self.header.cell_count_x as usize + x]
    }

    /// None on dry ground and outside the map.
    pub fn sample(&self, position_xz_m: Vec2) -> Option<WaterFlowSample> {
        let header = &self.header;
        let x = (position_xz_m.x - header.min_x_m) / header.cell_size_m;
        let z = (position_xz_m.y - header.min_z_m) / header.cell_size_m;
        let is_inside = x >= 0.0
            && z >= 0.0
            && x < header.cell_count_x as f32
            && z < header.cell_count_z as f32;
        if !is_inside || self.cell_near(x as i64, z as i64).depth_m <= 0.0 {
            return None;
        }
        // Blends the four nearest cell centers, leaving dry ones out: their height is the bank, not the water.
        let (low_x, low_z) = ((x - 0.5).floor(), (z - 0.5).floor());
        let (blend_x, blend_z) = (x - 0.5 - low_x, z - 0.5 - low_z);
        let mut sum = WaterFlowSample::default();
        let mut wet_weight = 0.0;
        for (offset_x, weight_x) in [(0, 1.0 - blend_x), (1, blend_x)] {
            for (offset_z, weight_z) in [(0, 1.0 - blend_z), (1, blend_z)] {
                let cell = self.cell_near(low_x as i64 + offset_x, low_z as i64 + offset_z);
                if cell.depth_m > 0.0 {
                    let weight = weight_x * weight_z;
                    sum.surface_height_m += weight * cell.surface_height_m;
                    sum.depth_m += weight * cell.depth_m;
                    sum.velocity_xz_mps +=
                        Vec2::new(cell.velocity_x_mps, cell.velocity_z_mps) * weight;
                    sum.foam += weight * cell.foam;
                    wet_weight += weight;
                }
            }
        }
        Some(WaterFlowSample {
            surface_height_m: sum.surface_height_m / wet_weight,
            depth_m: sum.depth_m / wet_weight,
            velocity_xz_mps: sum.velocity_xz_mps / wet_weight,
            foam: sum.foam / wet_weight,
        })
    }

    /// None for a map without water.
    pub fn find_banks(&self) -> Option<RiverBanks> {
        const ABOVE_WATER_M: f32 = 0.5; // more than the ground stays wet
        let wet_cells = || self.cells.iter().filter(|cell| cell.depth_m > 0.0);
        let highest_m = wet_cells()
            .map(|cell| cell.surface_height_m)
            .reduce(f32::max)?;
        let lowest_m = wet_cells()
            .map(|cell| cell.surface_height_m - cell.depth_m)
            .reduce(f32::min)?;
        let top_m = highest_m + ABOVE_WATER_M;
        let mut wet_heights = self.carry_heights_over_dry_cells();
        for height in &mut wet_heights {
            *height = (*height - lowest_m) / (top_m - lowest_m) * 2.0 - 1.0;
        }
        let header = &self.header;
        let max_x_m = header.min_x_m + header.cell_count_x as f32 * header.cell_size_m;
        let max_z_m = header.min_z_m + header.cell_count_z as f32 * header.cell_size_m;
        Some(RiverBanks {
            min_m: Vec3::new(header.min_x_m, lowest_m, header.min_z_m),
            max_m: Vec3::new(max_x_m, top_m, max_z_m),
            cell_count: [header.cell_count_x, header.cell_count_z],
            wet_heights,
        })
    }

    /// Once from the first cell to the last and once back carries the heights over all dry cells.
    fn carry_heights_over_dry_cells(&self) -> Vec<f32> {
        const FALL_PER_M: f32 = 0.25;
        let (count_x, count_z) = (
            i64::from(self.header.cell_count_x),
            i64::from(self.header.cell_count_z),
        );
        let straight_m = self.header.cell_size_m * FALL_PER_M;
        let aslant_m = straight_m * std::f32::consts::SQRT_2;
        let is_wet = |cell: &WaterFlowCell| cell.depth_m > 0.0;
        let own_height = |cell| {
            if is_wet(cell) {
                cell.surface_height_m
            } else {
                f32::MIN
            }
        };
        let mut heights: Vec<f32> = self.cells.iter().map(own_height).collect();
        let mut carry = |x: i64, z: i64, back: i64| {
            let index_of = |x: i64, z: i64| (z * count_x + x) as usize;
            let index = index_of(x, z);
            if is_wet(&self.cells[index]) {
                return;
            }
            let neighbors = [
                (x - back, z, straight_m),
                (x, z - back, straight_m),
                (x - 1, z - back, aslant_m),
                (x + 1, z - back, aslant_m),
            ];
            for (x, z, lower_m) in neighbors {
                if (0..count_x).contains(&x) && (0..count_z).contains(&z) {
                    heights[index] = heights[index].max(heights[index_of(x, z)] - lower_m);
                }
            }
        };
        for z in 0..count_z {
            (0..count_x).for_each(|x| carry(x, z, 1));
        }
        for z in (0..count_z).rev() {
            (0..count_x).rev().for_each(|x| carry(x, z, -1));
        }
        heights
    }
}
