//! Starting this program again beside itself.

use std::ffi::{OsStr, OsString};
use std::path::Path;

use plana_runtime::runtime::Runtime;

/// With them another run of the program finds the content of the open game, or that of `other_game`.
pub fn content_arguments(runtime: &Runtime, other_game: Option<&str>) -> Vec<OsString> {
    let files = &runtime.config().files;
    let own_folder = files.game_folder.as_deref().and_then(Path::to_str);
    let own_game = own_folder.or_else(|| runtime.game_name());
    let options = [
        ("--game", other_game.or(own_game).map(OsStr::new)),
        (
            "--content-root",
            files.content_root.as_deref().map(Path::as_os_str),
        ),
        (
            "--game-content-root",
            files
                .game_content_root
                .as_deref()
                .filter(|_| other_game.is_none())
                .map(Path::as_os_str),
        ),
    ];
    let given = options
        .into_iter()
        .filter_map(|(option, value)| Some([option.into(), value?.to_owned()]));
    given.flatten().collect()
}
