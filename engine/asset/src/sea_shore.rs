//! A beach and how waves arrive at it at several heights of the sea, in the space of the terrain model it was cooked from.

use crate::format::{AssetKind, Container, SeaShoreArrival, SeaShoreHeader, chunk};
use crate::metadata::all_finite;
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::math::Vec2;

/// Cells lie one after another along +X, then +Z.
#[derive(Clone, Debug, Default)]
pub struct SeaShoreMap {
    pub header: SeaShoreHeader,
    pub ground_heights_m: Vec<f32>,
    /// All cells of the lowest level, then those of the next one.
    pub arrivals: Vec<SeaShoreArrival>,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct SeaShoreSample {
    pub ground_height_m: f32,
    pub arrival: SeaShoreArrival,
}

impl SeaShoreMap {
    pub fn read(bytes: &[u8]) -> Result<Self> {
        Self::read_cells(bytes).context("sea shore map")
    }

    fn read_cells(bytes: &[u8]) -> Result<Self> {
        let container = Container::open(bytes, &[AssetKind::SeaShore])?;
        let header: SeaShoreHeader = container.record(chunk::SEA_SHORE_HEADER)?;
        let cell_count = u64::from(header.cell_count_x) * u64::from(header.cell_count_z);
        let map = Self {
            header,
            ground_heights_m: container.array(chunk::SEA_SHORE_GROUND, cell_count)?,
            arrivals: container.array(
                chunk::SEA_SHORE_ARRIVALS,
                cell_count.saturating_mul(header.level_count.into()),
            )?,
        };
        let is_usable = cell_count > 0
            && header.level_count > 0
            && header.cell_size_m > 0.0
            && header.level_step_m > 0.0
            && all_finite(&[
                header.cell_size_m,
                header.min_x_m,
                header.min_z_m,
                header.lowest_level_m,
                header.level_step_m,
            ]);
        if !is_usable
            || !all_finite(&map.ground_heights_m)
            || !all_finite(bytemuck::cast_slice(&map.arrivals))
        {
            bail!("the cells do not match the header");
        }
        Ok(map)
    }

    pub fn cells_per_level(&self) -> usize {
        self.header.cell_count_x as usize * self.header.cell_count_z as usize
    }

    /// None outside the map. A sea lower or higher than the baked levels gets the nearest one.
    pub fn sample(&self, position_xz_m: Vec2, sea_level_m: f32) -> Option<SeaShoreSample> {
        let header = &self.header;
        let at = (position_xz_m - Vec2::new(header.min_x_m, header.min_z_m)) / header.cell_size_m;
        let (count_x, count_z) = (header.cell_count_x as f32, header.cell_count_z as f32);
        if !(at.x >= 0.0 && at.y >= 0.0 && at.x < count_x && at.y < count_z) {
            return None;
        }
        let inside_x = (at.x - 0.5).clamp(0.0, count_x - 1.0);
        let inside_z = (at.y - 0.5).clamp(0.0, count_z - 1.0);
        let highest_level = (header.level_count - 1) as f32;
        let level =
            ((sea_level_m - header.lowest_level_m) / header.level_step_m).clamp(0.0, highest_level);
        let mut out = SeaShoreSample::default();
        for (z, weight_z) in nearest_two(inside_z, header.cell_count_z) {
            for (x, weight_x) in nearest_two(inside_x, header.cell_count_x) {
                let cell = z * header.cell_count_x as usize + x;
                let weight = weight_x * weight_z;
                out.ground_height_m += weight * self.ground_heights_m[cell];
                for (level, weight_level) in nearest_two(level, header.level_count) {
                    let arrival = &self.arrivals[level * self.cells_per_level() + cell];
                    let weight = weight * weight_level;
                    out.arrival.time_sec += weight * arrival.time_sec;
                    out.arrival.travel_x += weight * arrival.travel_x;
                    out.arrival.travel_z += weight * arrival.travel_z;
                    out.arrival.beach_slope += weight * arrival.beach_slope;
                }
            }
        }
        Some(out)
    }
}

/// The entries below and above a place between entries, with their weights.
fn nearest_two(place: f32, count: u32) -> [(usize, f32); 2] {
    let low = place as u32;
    let blend = place - low as f32;
    [
        (low as usize, 1.0 - blend),
        ((low + 1).min(count - 1) as usize, blend),
    ]
}
