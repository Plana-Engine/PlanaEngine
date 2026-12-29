//! Where each material breaks. The cuts are planes in a bent copy of space; bent back, they are rough, and what one
//! piece lost its neighbor has.

use plana_asset::fracture::FractureMaterial;
use plana_core::hash::mix_bits;
use plana_core::math::DVec3;

pub struct PieceSize {
    pub edge_m: f64,
    pub fewest: f64,
    pub most: f64,
}

/// How many pieces a model of this material breaks into.
pub fn piece_size_of(material: FractureMaterial) -> PieceSize {
    let (edge_m, fewest, most) = match material {
        FractureMaterial::Stone => (0.3, 24.0, 96.0),
        FractureMaterial::Wood => (0.2, 20.0, 80.0),
        FractureMaterial::Glass => (0.1, 40.0, 96.0),
        FractureMaterial::Metal => (0.5, 10.0, 32.0),
    };
    PieceSize {
        edge_m,
        fewest,
        most,
    }
}

/// A smooth random value from -1 to 1.
fn noise(point: DVec3, seed: u64) -> f64 {
    let cell = point.floor();
    let at = point - cell;
    let share = at * at * (DVec3::splat(3.0) - at * 2.0);
    let [x, y, z] = cell.to_array().map(|side| side as i64 as u64);
    let corner = |dx: u64, dy: u64, dz: u64| {
        let along_x = mix_bits(x.wrapping_add(dx) ^ seed.wrapping_mul(0x9E37_79B9_7F4A_7C15));
        let along_y = mix_bits(y.wrapping_add(dy) ^ along_x);
        let hash = mix_bits(z.wrapping_add(dz) ^ along_y);
        (hash >> 11) as f64 / (1_u64 << 52) as f64 - 1.0
    };
    let mix = |from: f64, to: f64, share: f64| from + (to - from) * share;
    let line = |dy, dz| mix(corner(0, dy, dz), corner(1, dy, dz), share.x);
    let plane = |dz| mix(line(0, dz), line(1, dz), share.y);
    mix(plane(0), plane(1), share.z)
}

pub struct Pattern {
    material: FractureMaterial,
    /// Along the fibers of wood.
    grain: DVec3,
    /// About the size of a piece where the cuts are planes. The bumps go with it.
    pub spacing_m: f64,
}

/// Wood breaks across its fibers so much less often than along them.
const FIBER_STRETCH: f64 = 5.0;

impl Pattern {
    pub fn new(material: FractureMaterial, size: DVec3) -> Self {
        let grain = if size.y >= size.x.max(size.z) {
            DVec3::Y
        } else if size.x >= size.z {
            DVec3::X
        } else {
            DVec3::Z
        };
        Self {
            material,
            grain,
            spacing_m: 0.0,
        }
    }

    /// So long are the edges that follow the bumps of a broken face.
    pub fn finest_edge_m(&self) -> f64 {
        let share = match self.material {
            FractureMaterial::Stone | FractureMaterial::Metal => 0.15,
            FractureMaterial::Wood => 0.07,
            // Flat.
            FractureMaterial::Glass => 1.0,
        };
        share * self.spacing_m
    }

    pub fn grain(&self) -> DVec3 {
        self.grain
    }

    /// Only stretched, not bent yet.
    pub fn stretch(&self, point: DVec3) -> DVec3 {
        match self.material {
            FractureMaterial::Wood => {
                let along = point.dot(self.grain);
                point + self.grain * (along / FIBER_STRETCH - along)
            }
            _ => point,
        }
    }
    fn unstretch(&self, point: DVec3) -> DVec3 {
        match self.material {
            FractureMaterial::Wood => {
                let along = point.dot(self.grain);
                point + self.grain * (along * FIBER_STRETCH - along)
            }
            _ => point,
        }
    }

    /// Splinters: each fiber ends somewhere else.
    fn fiber_shift(&self, point: DVec3) -> DVec3 {
        if self.material != FractureMaterial::Wood {
            return DVec3::ZERO;
        }
        let across = (point - self.grain * point.dot(self.grain)) / self.spacing_m;
        let shift = 0.13 * noise(across * 3.0, 11) + 0.07 * noise(across * 7.0, 12);
        self.grain * (shift * self.spacing_m)
    }

    fn bumps(&self, point: DVec3) -> DVec3 {
        let layers: &[(f64, f64)] = match self.material {
            FractureMaterial::Stone => &[(1.1, 0.10), (3.3, 0.045), (8.0, 0.016)],
            FractureMaterial::Wood => &[(1.5, 0.05)],
            FractureMaterial::Glass => &[],
            FractureMaterial::Metal => &[(1.3, 0.12), (4.0, 0.04)],
        };
        let mut moved = DVec3::ZERO;
        for &(frequency, height) in layers {
            let at = point * (frequency / self.spacing_m);
            moved +=
                DVec3::new(noise(at, 1), noise(at, 2), noise(at, 3)) * (height * self.spacing_m);
        }
        moved
    }

    /// To where the cuts are planes.
    pub fn bend(&self, point: DVec3) -> DVec3 {
        self.bend_stretched(self.stretch(point))
    }
    pub fn bend_stretched(&self, point: DVec3) -> DVec3 {
        let point = point + self.fiber_shift(point);
        point + self.bumps(point)
    }
    pub fn unbend(&self, bent: DVec3) -> DVec3 {
        const ROUNDS: usize = 16;
        let mut point = bent;
        for _ in 0..ROUNDS {
            point = bent - self.bumps(point);
        }
        // The shift goes along the grain only, and does not depend on where along it the point is.
        self.unstretch(point - self.fiber_shift(point))
    }

    /// One seed for each piece, about evenly spread, where the cuts are planes.
    pub fn place_seeds(&mut self, inner_points: &[DVec3], step_m: f64) -> Vec<DVec3> {
        const TRIES_PER_SPACING: usize = 40;
        const SMALLER: f64 = 0.96;
        let size = piece_size_of(self.material);
        let volume_m3 = inner_points.len() as f64 * step_m.powi(3);
        let wanted = (volume_m3 / size.edge_m.powi(3)).clamp(size.fewest, size.most) as usize;
        let mut drawn = 0_u64;
        let mut share = || {
            drawn = drawn.wrapping_add(0x9E37_79B9_7F4A_7C15);
            (mix_bits(drawn) >> 11) as f64 / (1_u64 << 53) as f64
        };
        let mut seeds: Vec<DVec3> = Vec::new();
        let longest = inner_points.iter().map(|&point| self.stretch(point));
        let (low, high) = longest
            .fold((DVec3::INFINITY, DVec3::NEG_INFINITY), |(low, high), at| {
                (low.min(at), high.max(at))
            });
        let mut spacing_m = (high - low).max_element();
        while seeds.len() < wanted && spacing_m > step_m * 0.5 {
            for _ in 0..TRIES_PER_SPACING {
                let chosen = (share() * inner_points.len() as f64) as usize;
                let beside = DVec3::new(share() - 0.5, share() - 0.5, share() - 0.5) * step_m;
                let seed = self.stretch(inner_points[chosen] + beside);
                let is_free = |other: &DVec3| other.distance(seed) > spacing_m;
                if seeds.len() < wanted && seeds.iter().all(is_free) {
                    seeds.push(seed);
                }
            }
            spacing_m *= SMALLER;
        }
        self.spacing_m = spacing_m;
        seeds
            .into_iter()
            .map(|seed| self.bend_stretched(seed))
            .collect()
    }
}
