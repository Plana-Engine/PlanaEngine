//! The images of a terrain as a grid of heights and layer weights.

use plana_core::math::{Vec2, Vec3, Vec4};

/// Heights and weights stand at the corners of the cells, one after another along +X, then +Z. The middle of the grid is
/// the origin.
#[derive(Clone, Debug)]
pub struct Heights {
    /// Along +X and +Z.
    pub corner_counts: [u32; 2],
    pub cell_size_m: f32,
    pub of_corners_m: Vec<f32>,
    /// Red is the first layer.
    pub layer_weights_rgba8: Vec<u32>,
}

#[derive(Clone, Copy, Debug)]
pub struct HeightSample {
    pub height_m: f32,
    pub normal: Vec3,
    pub layer_weights: Vec4,
}

pub fn unpack_weights(rgba8: u32) -> Vec4 {
    Vec4::from_array(rgba8.to_le_bytes().map(|byte| f32::from(byte) / 255.0))
}

impl Heights {
    pub fn cell_counts(&self) -> [u32; 2] {
        self.corner_counts.map(|corners| corners - 1)
    }
    pub fn index_of(&self, [x, z]: [u32; 2]) -> usize {
        z as usize * self.corner_counts[0] as usize + x as usize
    }
    pub fn height_m(&self, corner: [u32; 2]) -> f32 {
        self.of_corners_m[self.index_of(corner)]
    }

    fn half_size_in_cells(&self) -> Vec2 {
        let [x, z] = self.cell_counts().map(|cells| cells as f32 * 0.5);
        Vec2::new(x, z)
    }
    pub fn half_size_m(&self) -> Vec2 {
        self.half_size_in_cells() * self.cell_size_m
    }
    pub fn to_cells(&self, xz_m: Vec2) -> Vec2 {
        xz_m / self.cell_size_m + self.half_size_in_cells()
    }
    pub fn corner_xz_m(&self, [x, z]: [u32; 2]) -> Vec2 {
        (Vec2::new(x as f32, z as f32) - self.half_size_in_cells()) * self.cell_size_m
    }

    pub fn corner_normal(&self, [x, z]: [u32; 2]) -> Vec3 {
        let (west, north) = (x.saturating_sub(1), z.saturating_sub(1));
        let east = (x + 1).min(self.corner_counts[0] - 1);
        let south = (z + 1).min(self.corner_counts[1] - 1);
        let climb = |from: [u32; 2], to: [u32; 2], cells: u32| {
            (self.height_m(to) - self.height_m(from)) / (cells as f32 * self.cell_size_m)
        };
        let slope_x = climb([west, z], [east, z], east - west);
        let slope_z = climb([x, north], [x, south], south - north);
        Vec3::new(-slope_x, 1.0, -slope_z).normalize()
    }

    /// On the two triangles of the cell, which is cut from its lowest X and Z to its highest. Beside the grid it is
    /// the nearest edge.
    pub fn sample(&self, xz_m: Vec2) -> HeightSample {
        let [cells_x, cells_z] = self.cell_counts();
        let most = Vec2::new(cells_x as f32, cells_z as f32);
        let at = self.to_cells(xz_m).clamp(Vec2::ZERO, most);
        let cell = at.floor().min(most - 1.0);
        let within = at - cell;
        let [x, z] = [cell.x as u32, cell.y as u32];
        let side = if within.x > within.y {
            [x + 1, z]
        } else {
            [x, z + 1]
        };
        let corners = [
            ([x, z], 1.0 - within.max_element()),
            (side, (within.x - within.y).abs()),
            ([x + 1, z + 1], within.min_element()),
        ];
        let mut sample = HeightSample {
            height_m: 0.0,
            normal: Vec3::ZERO,
            layer_weights: Vec4::ZERO,
        };
        for (corner, share) in corners {
            sample.height_m += self.height_m(corner) * share;
            sample.normal += self.corner_normal(corner) * share;
            let weights = self.layer_weights_rgba8[self.index_of(corner)];
            sample.layer_weights += unpack_weights(weights) * share;
        }
        sample.normal = sample.normal.normalize();
        sample
    }
}
