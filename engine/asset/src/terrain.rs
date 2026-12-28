//! The heights and the layer weights of a terrain.

use crate::format::{AssetKind, Container, TerrainHeader, chunk};
use crate::material::MAX_MATERIAL_LAYERS;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::math::{Vec2, Vec3};
use plana_core::uuid::Uuid;

/// A terrain is drawn and collides in square tiles.
pub const TILE_CELLS: u32 = 64;
pub const MAX_SAMPLES_PER_SIDE: u32 = 8193;
pub const LAYER_COUNT: usize = MAX_MATERIAL_LAYERS;

/// Heights and weights stand at the corners of the cells, one after another along +X, then +Z. The middle of the terrain
/// is the origin.
#[derive(Clone, Debug, Default)]
pub struct Terrain {
    pub logical_path: String,
    /// `None` for one that was not read from a cooked file.
    pub content_hash: Option<Uuid>,
    pub header: TerrainHeader,
    /// From `header.lowest_m` at 0 to `header.highest_m` at 65535.
    pub heights: Vec<u16>,
    /// Red is the first layer.
    pub layer_weights_rgba8: Vec<u32>,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct TerrainSample {
    pub height_m: f32,
    pub normal: Vec3,
    /// Add up to 1.
    pub layer_weights: [f32; LAYER_COUNT],
}

impl TerrainHeader {
    /// Refuses a size that does not split into whole tiles.
    pub fn check(&self) -> Result<()> {
        let splits_into_tiles = |samples: u32| {
            samples > TILE_CELLS
                && samples <= MAX_SAMPLES_PER_SIDE
                && (samples - 1).is_multiple_of(TILE_CELLS)
        };
        if !splits_into_tiles(self.sample_count_x) || !splits_into_tiles(self.sample_count_z) {
            bail!(
                "a terrain has a multiple of {TILE_CELLS} and one more heights along each side, \
                 {MAX_SAMPLES_PER_SIDE} at most, such as 513 x 513 or 1025 x 2049, not {} x {}",
                self.sample_count_x,
                self.sample_count_z
            );
        }
        if !(self.cell_size_m.is_finite() && self.cell_size_m > 0.0) {
            bail!("the cell size of a terrain must be above 0");
        }
        if !(self.lowest_m.is_finite()
            && self.highest_m.is_finite()
            && self.highest_m > self.lowest_m)
        {
            bail!("the highest point of a terrain must be above its lowest");
        }
        Ok(())
    }

    /// The tiles along +X and +Z.
    pub fn tile_counts(&self) -> [u32; 2] {
        [
            (self.sample_count_x - 1) / TILE_CELLS,
            (self.sample_count_z - 1) / TILE_CELLS,
        ]
    }

    fn size_in_cells(&self) -> Vec2 {
        Vec2::new(
            (self.sample_count_x - 1) as f32,
            (self.sample_count_z - 1) as f32,
        )
    }
}

impl Terrain {
    pub fn read(logical_path: &str, bytes: &[u8]) -> Result<Self> {
        let container = Container::open(bytes, &[AssetKind::Terrain])?;
        let header: TerrainHeader = container.record(chunk::TERRAIN_HEADER)?;
        let sample_count = u64::from(header.sample_count_x) * u64::from(header.sample_count_z);
        let terrain = Self {
            logical_path: logical_path.to_owned(),
            content_hash: Some(container.content_hash()),
            header,
            heights: container.array(chunk::TERRAIN_HEIGHTS, sample_count)?,
            layer_weights_rgba8: container.array(chunk::TERRAIN_LAYERS, sample_count)?,
        };
        header.check()?;
        Ok(terrain)
    }

    fn sample_index(&self, x: u32, z: u32) -> usize {
        z as usize * self.header.sample_count_x as usize + x as usize
    }

    pub fn height_m(&self, x: u32, z: u32) -> f32 {
        let share = f32::from(self.heights[self.sample_index(x, z)]) / f32::from(u16::MAX);
        self.header.lowest_m * (1.0 - share) + self.header.highest_m * share
    }

    /// Where the corner of a cell is, in the space of the terrain.
    pub fn corner_m(&self, x: u32, z: u32) -> Vec3 {
        let from_middle = Vec2::new(x as f32, z as f32) - self.header.size_in_cells() * 0.5;
        let xz = from_middle * self.header.cell_size_m;
        Vec3::new(xz.x, self.height_m(x, z), xz.y)
    }

    /// From the heights around the corner, so tiles agree about it along their edges.
    pub fn corner_normal(&self, x: u32, z: u32) -> Vec3 {
        let west = x.saturating_sub(1);
        let east = (x + 1).min(self.header.sample_count_x - 1);
        let north = z.saturating_sub(1);
        let south = (z + 1).min(self.header.sample_count_z - 1);
        let cell_m = self.header.cell_size_m;
        let slope_x =
            (self.height_m(east, z) - self.height_m(west, z)) / ((east - west) as f32 * cell_m);
        let slope_z =
            (self.height_m(x, south) - self.height_m(x, north)) / ((south - north) as f32 * cell_m);
        Vec3::new(-slope_x, 1.0, -slope_z).normalize()
    }

    /// The surface above or below a position in the space of the terrain: the same two triangles per cell that are drawn
    /// and collide. None beside the terrain.
    pub fn sample(&self, position_xz_m: Vec2) -> Option<TerrainSample> {
        let size = self.header.size_in_cells();
        let in_cells = position_xz_m / self.header.cell_size_m + size * 0.5;
        if !(in_cells.x >= 0.0 && in_cells.y >= 0.0 && in_cells.x <= size.x && in_cells.y <= size.y)
        {
            return None;
        }
        let x = in_cells.x.floor().min(size.x - 1.0) as u32;
        let z = in_cells.y.floor().min(size.y - 1.0) as u32;
        let (along_x, along_z) = (in_cells.x - x as f32, in_cells.y - z as f32);
        // The cell is cut from its lowest X and Z to its highest.
        let side = if along_x > along_z {
            (x + 1, z)
        } else {
            (x, z + 1)
        };
        let corners = [
            ((x, z), 1.0 - along_x.max(along_z)),
            (side, (along_x - along_z).abs()),
            ((x + 1, z + 1), along_x.min(along_z)),
        ];
        let mut height_m = 0.0;
        let mut normal = Vec3::ZERO;
        let mut layer_weights = [0.0; LAYER_COUNT];
        for ((x, z), weight) in corners {
            height_m += self.height_m(x, z) * weight;
            normal += self.corner_normal(x, z) * weight;
            let packed = self.layer_weights_rgba8[self.sample_index(x, z)].to_le_bytes();
            for (sum, layer) in layer_weights.iter_mut().zip(packed) {
                *sum += f32::from(layer) * weight;
            }
        }
        let sum: f32 = layer_weights.iter().sum();
        layer_weights = if sum > 0.0 {
            layer_weights.map(|weight| weight / sum)
        } else {
            [1.0, 0.0, 0.0, 0.0]
        };
        Some(TerrainSample {
            height_m,
            normal: normal.normalize(),
            layer_weights,
        })
    }
}
