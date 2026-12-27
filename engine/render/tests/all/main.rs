mod camera;
mod pictures;
mod post_process;
mod rays;
mod sky;

fn is_near(value: f32, expected: f32, tolerance: f32) -> bool {
    (value - expected).abs() <= tolerance
}
