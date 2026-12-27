//! Draws a scene on the GPU. What it draws and how it looks is plain data that others fill.

mod arena;
mod assets;
pub mod camera;
mod clouds;
mod color_luts;
pub mod decals;
mod deform_jobs;
mod draw_lists;
mod frustum;
mod geometry;
mod globals;
pub mod gpu_types;
mod instances;
mod light_buffers;
pub mod light_clusters;
pub mod local_lights;
pub mod local_shadow_atlas;
mod materials;
mod meshes;
mod particle_emitters;
mod particle_slots;
mod passes;
mod post_process;
mod renderer;
pub mod scene;
pub mod settings;
mod shadow_cascades;
pub mod sky_atmosphere;
mod surface_pipelines;
mod textures;
mod transparent_order;
mod ui_textures;
mod uploads;

pub use renderer::{Picture, Renderer};
pub use ui_textures::SCENE_PICTURE;
