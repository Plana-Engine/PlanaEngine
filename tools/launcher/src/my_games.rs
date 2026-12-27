//! The person's own games, which lie outside the engine's folder. The engine makes, opens and packages them
//! (`plana --new-game`, `--game <folder>`, `--package`); this reads what to show of them and starts it.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::AtomicBool;

use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::disk::{path_text, read_json_file};
use plana_platform::known_games::read_known_games;
use plana_platform::process::run;

/// The product that builds games with code of their own (`scripts/release/build_release.py`).
pub const CODE_TOOLS: &str = "code_tools";
const PROJECT_FILE: &str = "plana_project.json";

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MyGame {
    pub folder: PathBuf,
    /// Of its folder and its crate.
    pub name: String,
    pub display_name: String,
}

impl MyGame {
    /// `None` when the folder holds no game.
    pub fn read(folder: &Path) -> Option<Self> {
        let project = read_json_file(&folder.join(PROJECT_FILE)).ok()?;
        Some(Self {
            folder: folder.to_owned(),
            name: project.get("Name")?.as_str()?.to_owned(),
            display_name: project.get("DisplayName")?.as_str()?.to_owned(),
        })
    }

    pub fn needs_code_tools(&self) -> bool {
        self.folder.join("Cargo.toml").is_file()
    }
}

/// Without those that were deleted or moved.
pub fn list_my_games(list_file: &Path) -> Vec<MyGame> {
    let folders = read_known_games(list_file);
    folders
        .iter()
        .filter_map(|folder| MyGame::read(folder))
        .collect()
}

/// Runs the engine to its end. The error is what it says is wrong.
pub(crate) fn run_engine(command: Command, stop: &AtomicBool) -> Result<()> {
    const ERROR_MARK: &str = "[ERROR]";
    let done = run(command, stop, || ())?;
    if done.exit_code == 0 {
        return Ok(());
    }
    let lines: Vec<_> = done.output_lines.iter().chain(&done.error_lines).collect();
    let first = lines.iter().position(|line| line.contains(ERROR_MARK));
    let told: Vec<_> = lines[first.unwrap_or(0)..]
        .iter()
        .map(|line| {
            line.trim_start_matches(ERROR_MARK)
                .trim_start_matches("[Cli]")
        })
        .map(str::trim)
        .collect();
    let reason = if told.is_empty() {
        format!("exit code {}", done.exit_code)
    } else {
        told.join("\n")
    };
    Err(Error::new(ErrorCode::Internal, reason))
}

/// Where a package of the game goes: a new folder in the one that the person chose.
pub fn package_folder(chosen: &Path, game: &MyGame) -> PathBuf {
    let mut folder = chosen.join(&game.name);
    let mut number = 2;
    while folder.exists() {
        folder = chosen.join(format!("{}_{number}", game.name));
        number += 1;
    }
    folder
}

pub(crate) fn no_game_in(folder: &Path) -> Error {
    let message = format!("{} holds no {PROJECT_FILE}", path_text(folder));
    Error::new(ErrorCode::Internal, message)
}
