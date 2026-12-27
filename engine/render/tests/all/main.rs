mod camera;
mod particles;
mod pictures;
mod post_process;
mod sky;
mod ui;
mod world_effects;

fn is_near(value: f32, expected: f32, tolerance: f32) -> bool {
    (value - expected).abs() <= tolerance
}
