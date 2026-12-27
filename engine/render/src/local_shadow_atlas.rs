//! Shares one shadow map out among the local lights: the nearer a light, the larger its tile.

use std::cmp::Reverse;

pub const CUBE_FACES: u32 = 6;

/// The smallest tile is this part of the side of the atlas.
const SMALLEST_DIVISOR: u32 = 16;

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ShadowCandidate {
    pub light: u32,
    /// The range of the light over its distance from the camera.
    pub priority: f32,
    /// Shines to all sides, so it needs a tile for each face of a cube.
    pub needs_cube: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ShadowTile {
    pub light: u32,
    pub face: u32,
    pub x: u32,
    pub y: u32,
    pub size: u32,
}

impl ShadowCandidate {
    pub fn tile_size(&self, atlas_resolution: u32) -> u32 {
        let divisor = match self.priority {
            1.5.. => 4,
            0.5.. => 8,
            _ => SMALLEST_DIVISOR,
        };
        let divisor = if self.needs_cube {
            (divisor * 2).min(SMALLEST_DIVISOR)
        } else {
            divisor
        };
        atlas_resolution / divisor
    }
}

fn even_bits(value: u32) -> u32 {
    (0..16).fold(0, |bits, bit| bits | (value >> bit) & (1 << bit))
}

/// Puts more tiles behind `tiles`, which keep their places and must not be smaller than the new ones. A light that no
/// longer fits gets none.
pub fn append_shadow_tiles(
    tiles: &mut Vec<ShadowTile>,
    candidates: &[ShadowCandidate],
    max_lights: u32,
    max_tiles: usize,
    atlas_resolution: u32,
) {
    let smallest = atlas_resolution / SMALLEST_DIVISOR;
    if smallest == 0 {
        return;
    }
    let size_of = |candidate: &ShadowCandidate| candidate.tile_size(atlas_resolution);
    let mut order: Vec<_> = candidates.iter().collect();
    order.sort_by(|a, b| {
        let by_size = Reverse(size_of(a)).cmp(&Reverse(size_of(b)));
        by_size.then(b.priority.total_cmp(&a.priority))
    });

    // Counted in the smallest tiles. As the sizes only shrink, going along a Z-order curve leaves no gaps.
    let area_of = |size: u32| (size / smallest).pow(2);
    let mut used: u32 = tiles.iter().map(|tile| area_of(tile.size)).sum();
    let mut lights = 0;
    for candidate in order {
        if lights == max_lights {
            break;
        }
        let faces = if candidate.needs_cube { CUBE_FACES } else { 1 };
        let size = size_of(candidate);
        let area = area_of(size);
        let fits = used + area * faces <= SMALLEST_DIVISOR.pow(2)
            && tiles.len() + faces as usize <= max_tiles;
        if !fits {
            continue;
        }
        for face in 0..faces {
            let place = used / area;
            tiles.push(ShadowTile {
                light: candidate.light,
                face,
                x: even_bits(place) * size,
                y: even_bits(place >> 1) * size,
                size,
            });
            used += area;
        }
        lights += 1;
    }
}
