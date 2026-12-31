mod input;
mod input_actions;
mod input_bindings;
mod input_prompts;
mod player_keys;

use plana_core::input::{InputFrame, KeyCode};
use plana_core::string_id::StringId;
use std::path::PathBuf;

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
