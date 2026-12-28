//! What the renderer and its shaders share, made from `shaders/GpuTypes.slang` by `build.rs`.
#![allow(
    clippy::default_trait_access,
    clippy::derivable_impls,
    clippy::excessive_precision,
    clippy::too_many_lines,
    clippy::unreadable_literal,
    missing_docs
)]

use plana_core::math::Mat4;

use crate::settings::VisualizationMode;

const IDENTITY: [[f32; 4]; 4] = [
    [1.0, 0.0, 0.0, 0.0],
    [0.0, 1.0, 0.0, 0.0],
    [0.0, 0.0, 1.0, 0.0],
    [0.0, 0.0, 0.0, 1.0],
];

include!(concat!(env!("OUT_DIR"), "/gpu_types.rs"));

pub fn columns(matrix: &Mat4) -> [[f32; 4]; 4] {
    matrix.to_cols_array_2d()
}
