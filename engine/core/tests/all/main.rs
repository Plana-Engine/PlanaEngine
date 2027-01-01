//! The tests of `plana_core` as one program, which links faster than one for each file.

mod asset_path;
mod bits;
mod game_timer;
mod ground_motion;
mod json;
mod json_library;
mod logging;
mod math;
mod names;
mod pacing;
mod random_plays;
mod reader;
mod reflection;
mod scene_files;
mod schema_upgrade;
mod small_values;
mod tasks;
mod ui_control;
mod ui_draw;

use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::math::Vec3;

fn parse(text: &str) -> Json {
    Json::parse(text.as_bytes()).expect("valid JSON")
}
#[track_caller]
fn message<T>(result: Result<T>) -> String {
    result.err().expect("a failure").message
}
#[track_caller]
fn assert_near(actual: f32, expected: f32, margin: f32) {
    assert!(
        (actual - expected).abs() <= margin,
        "{actual} is not within {margin} of {expected}"
    );
}
#[track_caller]
fn assert_near3(actual: Vec3, expected: Vec3, margin: f32) {
    let furthest = (actual - expected)
        .to_array()
        .map(f32::abs)
        .into_iter()
        .fold(0.0, f32::max);
    assert!(
        furthest <= margin,
        "{actual:?} is not within {margin} of {expected:?}"
    );
}
