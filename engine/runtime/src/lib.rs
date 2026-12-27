//! Runs a game: files, input, ticks, scenes, saves, and the recording of a play that can be replayed and rewound.

pub mod asset_cooking;
mod asset_recooker;
pub mod config;
pub mod entity_bounds;
pub mod frame_times;
pub mod input_log;
mod interpolation;
mod player_settings;
pub mod players;
mod preview_stage;
pub mod recording;
pub mod runtime;
mod scene_assets;
pub mod sequences;
pub mod sounds;
