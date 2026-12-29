//! Cooked asset files: their formats, how they are read, and what is loaded while the game runs.

pub mod animation;
pub mod asset_manager;
pub mod avatar_json;
pub mod builtin_primitives;
pub mod cloth_folds;
pub mod fold_poses;
pub mod format;
pub mod fracture;
pub mod humanoid;
pub mod lease;
pub mod manifest;
pub mod material;
pub mod material_rule;
pub mod mesh;
pub mod mesh_codec;
pub mod mesh_geometry;
mod metadata;
pub mod mmd_rig;
pub mod named_assets;
pub mod rig_names;
pub mod sea_shore;
pub mod skeleton;
pub mod source_files;
pub mod spring_bones;
pub mod terrain;
pub mod texture;
pub mod water_flow;
