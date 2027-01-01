//! What every other module stands on: errors, JSON, math, names, reflection, logging.

extern crate self as plana_core;

pub mod angle;
pub mod asset_path;
pub mod background;
pub mod bits;
pub mod blocking;
pub mod bytes;
pub mod engine_assets;
pub mod error;
pub mod files;
pub mod game_timer;
pub mod ground_motion;
pub mod hash;
mod heap_samples;
pub mod heap_use;
pub mod input;
pub mod json;
pub mod json_library;
pub mod logging;
pub mod math;
pub mod measuring;
pub mod names;
pub mod pacing;
pub mod particle_playback;
pub mod person_id;
pub mod random;
pub mod random_plays;
pub mod reader;
pub mod reflect;
pub mod scene_files;
pub mod schema_upgrade;
pub mod sections;
pub mod srgb;
pub mod string_id;
mod thread_clock;
pub mod ui_control;
pub mod ui_draw;
pub mod uuid;
pub mod workers;

/// Of every cooked sound and of what is played.
pub const AUDIO_SAMPLE_RATE_HZ: u32 = 48_000;

/// For games: one outside the engine has only the crates of the engine without naming them in its Cargo.toml.
pub use log;
pub use reflect::{NamedEnum, Reflect};
