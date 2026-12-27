mod anti_aliasing;
mod camera;
mod exposure;
mod pictures;
mod post_process;
mod sky;
mod ui;

fn is_near(value: f32, expected: f32, tolerance: f32) -> bool {
    (value - expected).abs() <= tolerance
}
