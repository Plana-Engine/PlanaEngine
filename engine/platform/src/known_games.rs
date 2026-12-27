//! The folders of the games that were made or opened on this PC, for the launcher to show. They can lie anywhere.

use std::path::{Path, PathBuf};

use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;

use crate::disk::{path_text, read_json_file, write_file_atomic};
use crate::file_system::user_data_folder;

const LONGEST_LIST: usize = 50;

/// The file that every engine of this person shares.
pub fn default_list_file() -> Option<PathBuf> {
    Some(user_data_folder("plana")?.join("known_games.json"))
}

/// The newest first. Empty when nothing was opened yet.
pub fn read_known_games(list_file: &Path) -> Vec<PathBuf> {
    let list = read_json_file(list_file).unwrap_or_default();
    let folders = list.get("Folders").map_or(&[][..], Json::elements);
    let folders = folders.iter().filter_map(Json::as_str);
    folders.map(PathBuf::from).collect()
}

/// Puts the game first in the list.
pub fn remember_game(list_file: &Path, game: &Path) -> Result<()> {
    let mut folders = read_known_games(list_file);
    folders.retain(|known| known != game);
    folders.insert(0, game.to_owned());
    folders.truncate(LONGEST_LIST);
    let folders: Vec<_> = folders.iter().map(|folder| path_text(folder)).collect();
    let list = json_object! { "Folders": folders };
    write_file_atomic(list_file, list.to_canonical_text().as_bytes())
}
