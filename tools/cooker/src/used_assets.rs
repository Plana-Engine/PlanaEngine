//! Which engine assets a game can load, and whether its package could miss one.

use std::collections::BTreeSet;
use std::path::Path;

use crate::asset_follower::{AssetFollower, ContentFolder};
use crate::files::{self, cooked_path_of};
use crate::texture::is_image_extension;
use plana_asset::builtin_primitives::is_builtin_asset_path;
use plana_asset::named_assets::{
    EDITOR_CONTENT_PREFIX, FOLDERS_WITHOUT_GAME_CODE, find_asset_names, find_quoted_names, is_code,
};
use plana_asset::source_files::{MATERIAL_SUFFIX, SEA_SHORE_SUFFIX, WATER_FLOW_SUFFIX, has_suffix};
use plana_asset::source_files::{MODEL_EXTENSIONS, lower_extension};
use plana_core::asset_path::write_in_code;
use plana_core::engine_assets::ENGINE_CODE_ASSETS;
use plana_core::error::{Error, Result};
use plana_core::scene_files::scene_of_entity_file;
use plana_platform::disk::read_file;
use plana_platform::pak::PakFileList;

const ENGINE_ROOT: &str = "engine://";
const GAME_LOCAL_ROOT: &str = "game://local/";

pub struct GameFolders<'a> {
    pub engine_content: &'a Path,
    pub cooked_engine: &'a Path,
    /// samples/<name>: its code names assets too.
    pub game: &'a Path,
}

pub struct UsedEngineAssets {
    /// The cooked files ("cooked/<hash>.passet") of the engine assets a game can load.
    pub cooked_paths: BTreeSet<String>,
    /// The engine files that the game does not name and that need an asset not listed above.
    pub files_without_assets: BTreeSet<String>,
}

struct GameFile {
    logical_path: String,
    text: Vec<u8>,
    is_code: bool,
}

/// Without the cooked assets, which can be gigabytes.
fn read_game_files(folders: &GameFolders) -> Result<Vec<GameFile>> {
    let sources = [
        files::files_under("game", &folders.game.join("content"), &["local", "cooked"]),
        files::files_under("source", folders.game, &FOLDERS_WITHOUT_GAME_CODE),
    ];
    let mut read = Vec::new();
    for source in &sources {
        for (logical_path, file) in source.list_files()? {
            let is_code = is_code(&logical_path);
            if is_code || logical_path.ends_with(".json") {
                read.push(GameFile {
                    text: read_file(&file)?,
                    logical_path,
                    is_code,
                });
            }
        }
    }
    Ok(read)
}

/// Files that games load only as cooked assets: one that no cook lists is missing at run time, though its file is there.
fn is_loaded_only_cooked(name: &str) -> bool {
    let extension = lower_extension(Path::new(name));
    is_image_extension(&extension)
        || MODEL_EXTENSIONS.contains(&extension.as_str())
        || has_suffix(name, MATERIAL_SUFFIX)
        || has_suffix(name, WATER_FLOW_SUFFIX)
        || has_suffix(name, SEA_SHORE_SUFFIX)
}

fn is_asset(engine: &ContentFolder, name: &str) -> bool {
    if name.starts_with(EDITOR_CONTENT_PREFIX) {
        return false;
    }
    engine.assets().contains(name)
        || (engine.has_file(name) && !is_loaded_only_cooked(name))
        || is_builtin_asset_path(name)
        || engine.models().contains(name)
}

fn check_names(engine: &ContentFolder, files: &[GameFile]) -> Result<()> {
    let mut problems = String::new();
    for file in files {
        let path = &file.logical_path;
        for found in find_quoted_names(&file.text, GAME_LOCAL_ROOT) {
            let name = &found.name;
            problems += &format!("\n  {path}: '{name}' is local-only content");
        }
        for found in find_quoted_names(&file.text, ENGINE_ROOT) {
            let name = &found.name;
            if !is_asset(engine, name) {
                problems += &format!("\n  {path}: '{name}' is no asset that games can use");
            } else if file.is_code && !found.is_in_path_type() {
                problems += &format!(
                    "\n  {path}: '{name}' is in a plain string; write {}",
                    write_in_code(name)
                );
            }
        }
    }
    if problems.is_empty() {
        return Ok(());
    }
    Err(Error::refused(format!(
        "packaging cannot find these engine assets. Write the whole name, in code straight into its path type; \
             only names of the game's own content can be put together \
             (AssetPath::in_game):{problems}"
    )))
}

fn list_engine_files(engine: &ContentFolder) -> Result<PakFileList> {
    files::files_under("engine", &engine.folder, &["local", "cooked", "editor"]).list_files()
}

fn add_names_in_cooked_assets(game: &ContentFolder, follower: &mut AssetFollower) -> Result<()> {
    for asset in game.assets().members().values() {
        follower.add_names(&read_file(&game.cooked_file(cooked_path_of(asset)))?);
    }
    Ok(())
}

/// Whether each asset that the file names, itself or through the models and files it names, is among the cooked paths.
fn has_its_assets(
    engine: &ContentFolder,
    cooked_paths: &BTreeSet<String>,
    file: &str,
) -> Result<bool> {
    let mut seen = BTreeSet::from([file.to_owned()]);
    let mut waiting = vec![file.to_owned()];
    while let Some(name) = waiting.pop() {
        waiting.extend(engine.entity_files_of(&name));
        if let Some(asset) = engine.assets().get(&name) {
            if !cooked_paths.contains(cooked_path_of(asset)) {
                return Ok(false);
            }
            continue;
        }
        let text = if let Some(model) = engine.models().get(&name) {
            model.to_compact_text().into_bytes()
        } else if name.ends_with(".json") && engine.has_file(&name) {
            read_file(&engine.file_of(&name))?
        } else {
            Vec::new()
        };
        for found in find_asset_names(&text, ENGINE_ROOT) {
            if seen.insert(found.name.clone()) {
                waiting.push(found.name);
            }
        }
    }
    Ok(true)
}

/// Fails when packaging could miss an engine asset the game loads: its data or code names one ("engine://...") that does
/// not exist, which is also how the start of a name put together at run time shows, or its code holds a name in a plain
/// string instead of a path type.
pub fn find_used_engine_assets(
    folders: &GameFolders,
    cooked_game: &Path,
) -> Result<UsedEngineAssets> {
    let engine = ContentFolder::open(ENGINE_ROOT, folders.engine_content, folders.cooked_engine)?;
    let files = read_game_files(folders)?;
    check_names(&engine, &files)?;
    let engine_files = list_engine_files(&engine)?;
    let mut follower = AssetFollower::new(&engine);
    for name in ENGINE_CODE_ASSETS {
        follower.add_assets_under(name);
    }
    for file in &files {
        follower.add_names(&file.text);
    }
    let game = ContentFolder::open("game://", &folders.game.join("content"), cooked_game)?;
    add_names_in_cooked_assets(&game, &mut follower)?;
    follower.follow()?;
    let (names, cooked_paths) = follower.into_parts();
    let mut files_without_assets = BTreeSet::new();
    for path in engine_files
        .keys()
        .filter(|path| path.ends_with(".json") && !names.contains(*path))
    {
        // All of a scene is packed, or nothing.
        let scene = scene_of_entity_file(path);
        if !has_its_assets(&engine, &cooked_paths, scene.as_ref().unwrap_or(path))? {
            files_without_assets.insert(path.clone());
        }
    }
    Ok(UsedEngineAssets {
        cooked_paths,
        files_without_assets,
    })
}
