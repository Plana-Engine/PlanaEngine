//! The engine's ECS, reflection, scenes and prefabs in Rust: a trial that never goes to main.

extern crate self as plana_ecs;

pub mod angle;
pub mod asset_path;
pub mod components;
pub mod entity;
pub mod error;
pub mod files;
pub mod hash;
pub mod json;
pub mod links;
pub mod log;
pub mod math;
pub mod pool;
pub mod prefab;
pub mod random;
pub mod reader;
pub mod reflect;
pub mod scene;
pub mod scheduler;
pub mod string_id;
pub mod system;
pub mod time;
pub mod tuning_file;
pub mod uuid;
pub mod view;
pub mod world;
pub mod world_systems;

pub use plana_ecs_derive::{Component, NamedEnum, Reflect};
