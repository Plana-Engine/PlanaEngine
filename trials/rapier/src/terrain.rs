//! Ground from a grid of heights.

use crate::rapier::parry::utils::Array2;
use crate::rapier::prelude::*;

/// `corners` x `corners` heights over a square of `size` metres around the origin.
pub fn terrain(corners: usize, size: Real, height: impl Fn(Real, Real) -> Real) -> ColliderBuilder {
    let at = |index: usize| (index as Real / (corners - 1) as Real - 0.5) * size;
    let heights: Vec<Real> = (0..corners)
        .flat_map(|column| (0..corners).map(move |row| (column, row)))
        .map(|(x, z)| height(at(x), at(z)))
        .collect();
    let grid = Array2::new(corners, corners, heights);
    ColliderBuilder::heightfield_with_flags(grid, Vector::new(size, 1.0, size), HeightFieldFlags::FIX_INTERNAL_EDGES)
}

pub fn hills(x: Real, z: Real) -> Real {
    2.0 * (x * 0.11).sin() * (z * 0.13).cos() + 0.25 * (x * 0.7).sin() * (z * 0.6).sin()
}
