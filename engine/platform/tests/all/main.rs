//! The C++ tests of `tests/platform`, and of input and files in the other folders, in Rust.

mod gamepad;
mod headless;
mod input_actions;
mod input_bindings;
mod input_prompts;
mod local_players;

use std::path::PathBuf;

use plana_core::string_id::StringId;
use plana_platform::input::{InputFrame, KeyCode};

fn id(text: &str) -> StringId {
    StringId::new(text)
}

fn repository() -> PathBuf {
    PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../.."))
}

fn holding(keys: &[KeyCode]) -> InputFrame {
    let mut frame = InputFrame::default();
    keys.iter().for_each(|&key| frame.keys.down.insert(key));
    frame
}
