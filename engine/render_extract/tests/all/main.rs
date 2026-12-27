mod color_lut;
mod graphics_quality;
mod look;
mod post_process_volume;
mod sky;

use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, Reflect};

fn is_near(value: f32, expected: f32) -> bool {
    (value - expected).abs() <= 1e-5
}

/// The value of the field at `index`.
fn read<T: Reflect>(value: &T, index: usize) -> Json {
    value.read_field(index, FieldFilter::All)
}
