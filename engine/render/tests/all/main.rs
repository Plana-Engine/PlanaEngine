mod anti_aliasing;
mod camera;
mod decals;
mod exposure;
mod light_clusters;
mod lighting;
mod local_shadows;
mod occlusion;
mod pictures;
mod post_process;
mod rays;
mod reflections;
mod sky;
mod ui;
mod visualization_modes;

fn is_near(value: f32, expected: f32, tolerance: f32) -> bool {
    (value - expected).abs() <= tolerance
}
