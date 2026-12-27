mod anti_aliasing;
mod camera;
mod decals;
mod exposure;
mod light_clusters;
mod lighting;
mod local_shadows;
mod occlusion;
mod particles;
mod pictures;
mod post_process;
mod probe_gi;
mod rays;
mod reflections;
mod sky;
mod surface_code;
mod ui;
mod visualization_modes;
mod world_effects;

fn is_near(value: f32, expected: f32, tolerance: f32) -> bool {
    (value - expected).abs() <= tolerance
}
