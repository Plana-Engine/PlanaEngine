//! Cooks what changed in the content of a checkout before the engine reads it. While the engine runs, it does so itself.

use std::path::Path;
use std::process::{Command, Stdio};

use log::warn;
use plana_platform::disk::path_text;
use plana_runtime::asset_cooking::find_cooker;

use crate::game::find_games_folder;
use crate::options::DevelopmentOptions;

/// Does nothing in an installed engine, whose content comes cooked, nor for content from folders of the caller's own.
/// The answer is whether nothing is wrong with what it cooked.
pub fn cook_changed_content(options: &DevelopmentOptions) -> bool {
    if let Some(project) = &options.project {
        return find_cooker().is_none_or(|cooker| cook(&cooker, &project.join("content")));
    }
    let Some(games) = find_games_folder() else {
        return true;
    };
    let root = games.parent().unwrap_or(&games);
    if !root.join("Cargo.toml").is_file() {
        return true;
    }
    let Some(cooker) = find_cooker() else {
        warn!("Changed assets stay as they were: plana_cooker is not built (cargo build)");
        return true;
    };
    let mut is_cooked = true;
    if options.play.content_root.is_none() {
        is_cooked &= cook(&cooker, &root.join("content"));
    }
    if let (Some(game), None) = (&options.game, &options.play.game_content_root) {
        is_cooked &= cook(&cooker, &games.join(game).join("content"));
    }
    is_cooked
}

pub fn cook(cooker: &Path, content: &Path) -> bool {
    let mut command = Command::new(cooker);
    command.arg("--content").arg(content);
    // What the engine prints there may be the answers to an agent.
    command.stdout(Stdio::null());
    let is_done = command.status().is_ok_and(|status| status.success());
    if !is_done {
        warn!("Some assets of {} are not cooked", path_text(content));
    }
    is_done
}
