//! Cooks what changed in the content of a checkout before the engine reads it. While the engine runs, it does so itself.

use std::path::Path;
use std::process::{Command, Stdio};

use log::warn;
use plana_platform::disk::path_text;
use plana_runtime::asset_cooking::find_cooker;

use crate::game::find_games_folder;

/// Does nothing in an installed engine, whose content comes cooked.
pub fn cook_changed_content(game: Option<&str>) {
    let Some(games) = find_games_folder() else {
        return;
    };
    let root = games.parent().unwrap_or(&games);
    if !root.join("Cargo.toml").is_file() {
        return;
    }
    let Some(cooker) = find_cooker() else {
        warn!("Changed assets stay as they were: plana_cooker is not built (cargo build)");
        return;
    };
    let game_content = game.map(|name| games.join(name).join("content"));
    for content in [Some(root.join("content")), game_content]
        .into_iter()
        .flatten()
    {
        cook(&cooker, &content);
    }
}

fn cook(cooker: &Path, content: &Path) {
    let mut command = Command::new(cooker);
    command.arg("--content").arg(content);
    // What the engine prints there may be the answers to an agent.
    command.stdout(Stdio::null());
    let is_done = command.status().is_ok_and(|status| status.success());
    if !is_done {
        warn!("Some assets of {} are not cooked", path_text(content));
    }
}
