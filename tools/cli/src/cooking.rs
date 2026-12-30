//! Cooks what changed in the content of a checkout, and of a game outside it, before the engine reads it. While the engine runs, it does so itself.

use std::path::Path;
use std::process::{Command, Stdio};

use log::warn;
use plana_launch::options::PlayOptions;
use plana_platform::disk::path_text;
use plana_runtime::asset_cooking::find_cooker;

use crate::game::{GameFolder, find_samples_folder};
use crate::old_content::convert_local_content;

/// Leaves the content of an installed engine, which comes cooked, and content from folders of the caller's own.
/// The answer is whether nothing is wrong with what it cooked.
pub fn cook_changed_content(options: &PlayOptions, game: Option<&GameFolder>) -> bool {
    let root = find_samples_folder().and_then(|games| Some(games.parent()?.to_owned()));
    let checkout = root.filter(|root| root.join("Cargo.toml").is_file());
    let mut contents = Vec::new();
    if let (Some(checkout), None) = (&checkout, &options.content_root) {
        let content = checkout.join("engine/content");
        convert_local_content(&content.join("local"));
        contents.push(content);
    }
    if let (Some(game), None) = (game, &options.game_content_root)
        && (checkout.is_some() || game.is_outside)
    {
        contents.push(game.path.join("content"));
    }
    if contents.is_empty() {
        return true;
    }
    let Some(cooker) = find_cooker() else {
        warn!("Changed assets stay as they were: plana_cooker is not built (cargo build)");
        return true;
    };
    let mut is_cooked = true;
    for content in contents {
        is_cooked &= cook(&cooker, &content);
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
