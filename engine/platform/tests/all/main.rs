//! The C++ tests of `tests/platform`, and of input and files in the other folders, in Rust.

mod disk;
mod file_system;
mod gamepad;
mod headless;
mod input_actions;
mod input_bindings;
mod input_prompts;
mod local_players;
mod pak;
mod process;

use std::path::{Path, PathBuf};

use plana_core::string_id::StringId;
use plana_platform::input::{InputFrame, KeyCode};

fn id(text: &str) -> StringId {
    StringId::new(text)
}

/// A folder of the test's own, gone when it is dropped.
fn temporary_folder() -> tempfile::TempDir {
    tempfile::tempdir().expect("a temporary folder")
}

fn put(file: &Path, text: impl AsRef<[u8]>) {
    std::fs::create_dir_all(file.parent().expect("a folder")).expect("a folder can be made");
    std::fs::write(file, text).expect("a file can be written");
}

fn repository() -> PathBuf {
    PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../.."))
}

fn holding(keys: &[KeyCode]) -> InputFrame {
    let mut frame = InputFrame::default();
    keys.iter().for_each(|&key| frame.keys.down.insert(key));
    frame
}
