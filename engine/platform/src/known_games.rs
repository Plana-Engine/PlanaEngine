//! Finds the person's own games on this PC, for the launcher and the Editor to list. They can lie anywhere.

use std::path::{Path, PathBuf};

use plana_core::error::Result;
use plana_core::json_object;

use crate::disk::{path_text, read_json_file, real_path, write_file_atomic};
use crate::file_system::user_data_folder;
use crate::process::executable_folder;

/// With it a folder is a game.
pub const PROJECT_FILE: &str = "plana_project.json";
/// Where new games go when nothing else is chosen.
const USUAL_FOLDER: &str = "PlanaGames";
const LONGEST_LIST: usize = 50;

pub fn is_game(folder: &Path) -> bool {
    folder.join(PROJECT_FILE).is_file()
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct KnownGames {
    /// Remembers the games that were made or opened. Every engine of this person shares it.
    pub list_file: PathBuf,
    /// Searched for games too, as are the folders around the remembered ones.
    pub usual_folders: Vec<PathBuf>,
}

impl KnownGames {
    pub fn of_this_person() -> Option<Self> {
        let programs = executable_folder();
        // `C:\PlanaGames` beside the engine in `C:\Plana`.
        let beside_engine = programs.ancestors().map(Path::to_owned);
        let places = std::env::home_dir().into_iter().chain(beside_engine);
        Some(Self {
            list_file: user_data_folder("plana")?.join("known_games.json"),
            usual_folders: places.map(|place| place.join(USUAL_FOLDER)).collect(),
        })
    }

    /// The one that the Editor opened last comes first; those that nobody opened yet are at the end, by path.
    pub fn find(&self) -> Vec<PathBuf> {
        let mut games = self.read_remembered();
        let around = games.iter().filter_map(|game| game.parent());
        let usual = self.usual_folders.iter().map(|folder| real_path(folder));
        let mut searched: Vec<_> = around.map(Path::to_owned).chain(usual).collect();
        searched.sort();
        searched.dedup();
        let mut found: Vec<_> = searched
            .iter()
            .filter_map(|folder| folder.read_dir().ok())
            .flat_map(|entries| entries.flatten().map(|entry| entry.path()))
            .filter(|folder| is_game(folder) && !games.contains(folder))
            .collect();
        found.sort();
        games.append(&mut found);
        games
    }

    /// Without those that were deleted or moved.
    fn read_remembered(&self) -> Vec<PathBuf> {
        let list = read_json_file(&self.list_file).unwrap_or_default();
        let folders = list["folders"].texts().map(PathBuf::from);
        folders.filter(|folder| is_game(folder)).collect()
    }

    /// The Editor opens the game: it comes first from now on.
    pub fn put_first(&self, game: &Path) -> Result<()> {
        let mut games = self.read_remembered();
        games.retain(|known| known != game);
        games.insert(0, game.to_owned());
        self.write(&games)
    }

    /// The game was made or run. Leaves the order of the others as it is.
    pub fn remember(&self, game: &Path) -> Result<()> {
        let mut games = self.read_remembered();
        if games.iter().any(|known| known == game) {
            return Ok(());
        }
        games.truncate(LONGEST_LIST - 1);
        games.push(game.to_owned());
        self.write(&games)
    }

    fn write(&self, games: &[PathBuf]) -> Result<()> {
        let games = games.iter().take(LONGEST_LIST);
        let folders: Vec<_> = games.map(|folder| path_text(folder)).collect();
        let list = json_object! { "folders": folders };
        write_file_atomic(&self.list_file, list.to_canonical_text().as_bytes())
    }
}
