//! The person's own games, which lie outside the engine's folder. The engine makes, opens and packages them
//! (`plana --new-game`, `--game <folder>`, `--package`); this reads what to show of them and starts it.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::AtomicBool;

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_platform::disk::{path_text, read_file, read_json_file, write_file_atomic};
use plana_platform::known_games::{KnownGames, find_project_file};
use plana_platform::process::run;

/// The product that builds games with code of their own (`scripts/release/build_release.py`).
pub const CODE_TOOLS: &str = "code_tools";

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct MyGame {
    pub folder: PathBuf,
    /// Of its folder and its crate.
    pub name: String,
    pub display_name: String,
}

impl MyGame {
    pub fn read(folder: &Path) -> Result<Self> {
        let file = find_project_file(folder)?;
        let project = read_json_file(&file)?;
        let read_text = |key: &str| {
            let text = project.get(key).and_then(Json::as_str).map(str::to_owned);
            text.ok_or_else(|| Error::invalid(format!("{} has no '{key}'", path_text(&file))))
        };
        Ok(Self {
            folder: folder.to_owned(),
            name: read_text("name")?,
            display_name: read_text("display_name")?,
        })
    }

    pub fn needs_code_tools(&self) -> bool {
        self.folder.join("Cargo.toml").is_file()
    }
}

pub fn list_my_games(known: &KnownGames) -> Vec<MyGame> {
    let folders = known.find();
    folders
        .iter()
        .filter_map(|folder| MyGame::read(folder).ok())
        .collect()
}

/// The game whose `.plana` file was double-clicked. Every launcher leaves it here, and the one with the window takes it:
/// a second launcher only brings that window to the front.
#[derive(Clone, Debug)]
pub struct ClickedGame {
    pub file: PathBuf,
}

impl ClickedGame {
    pub fn leave(&self, project_file: &Path) -> Result<()> {
        write_file_atomic(&self.file, path_text(project_file).as_bytes())
    }

    /// The game's folder, once for each click.
    pub fn take(&self) -> Option<PathBuf> {
        if !self.file.exists() {
            return None;
        }
        let project_file = read_file(&self.file).ok()?;
        std::fs::remove_file(&self.file).ok()?;
        let project_file = PathBuf::from(String::from_utf8(project_file).ok()?);
        project_file.parent().map(Path::to_owned)
    }
}

/// Runs the engine to its end. The error is what it says is wrong.
pub(crate) fn run_engine(command: Command, stop: &AtomicBool) -> Result<()> {
    let done = run(command, stop, || ())?;
    if done.exit_code == 0 {
        Ok(())
    } else {
        Err(Error::new(ErrorCode::Internal, done.engine_error()))
    }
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
