mod anti_aliasing;
mod camera;
mod character_deform;
mod decals;
mod exposure;
mod far_lights;
mod fog;
mod growth;
mod light_clusters;
mod lighting;
mod local_shadows;
mod measuring;
mod memory;
mod mesh_copies;
mod meshes;
mod occlusion;
mod particles;
mod pictures;
mod post_process;
mod probe_gi;
mod rays;
mod reflection_probes;
mod reflections;
mod shader_files;
mod sky;
mod sky_texture;
mod surface_code;
mod terrain;
mod toon;
mod traced_shadows;
mod ui;
mod visualization_modes;
mod water;
mod world_effects;

fn is_near(value: f32, expected: f32, tolerance: f32) -> bool {
    (value - expected).abs() <= tolerance
}
