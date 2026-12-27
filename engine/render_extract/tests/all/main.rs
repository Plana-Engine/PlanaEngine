//! What a world looks like to the renderer.

mod cameras;
mod characters;
mod color_lut;
mod graphics_quality;
mod landscape;
mod light_sources;
mod look;
mod motion_history;
mod post_process_volume;
mod scene;
mod sky;
mod stage;
mod viewer_camera;

use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, Reflect};

fn is_near(value: f32, expected: f32) -> bool {
    (value - expected).abs() <= 1e-5
}

/// The value of the field at `index`.
fn read<T: Reflect>(value: &T, index: usize) -> Json {
    value.read_field(index, FieldFilter::All)
}
