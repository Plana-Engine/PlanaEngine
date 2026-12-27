mod camera;
mod decals;
mod light_clusters;
mod lighting;
mod local_shadows;
mod occlusion;
mod pictures;
mod post_process;
mod rays;
mod sky;
mod ui;

fn is_near(value: f32, expected: f32, tolerance: f32) -> bool {
    (value - expected).abs() <= tolerance
}
