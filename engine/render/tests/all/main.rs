mod camera;
mod decals;
mod light_clusters;
mod local_shadows;
mod pictures;
mod sky;

fn is_near(value: f32, expected: f32, tolerance: f32) -> bool {
    (value - expected).abs() <= tolerance
}
