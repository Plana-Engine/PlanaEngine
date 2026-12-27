//! Which engine assets a game can load, and whether its package could miss one.

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};

use memchr::memmem;

use crate::asset_follower::{AssetFollower, AssetName, ContentFolder, find_asset_names};
use crate::files::{
    self, MODEL_EXTENSIONS, cooked_path_of, list_cooked_paths, load_manifest, manifest_path_in,
    path_text,
};
use crate::material::is_material_file_name;
use crate::pak::{PakFileList, PakSource, list_pak_files};
use crate::sea_shore::is_sea_shore_file_name;
use crate::texture::is_image_extension;
use crate::water_flow::is_water_flow_file_name;
use plana_asset::builtin_primitives::is_builtin_asset_path;
use plana_core::asset_path::PREFAB_SUFFIX;
use plana_core::engine_assets::ENGINE_CODE_ASSETS;
use plana_core::error::{Error, ErrorCode, Result};

const ENGINE_ROOT: &str = "engine://";
const ENGINE_LOCAL_ROOT: &str = "engine://local/";
pub const EDITOR_CONTENT_PREFIX: &str = "engine://editor/";
const ENGINE_ASSET_LISTS: [&str; 2] = ["/engine_assets.rs", "/EngineAssets.h"];

pub struct GameFolders {
    /// With cooked/ in it.
    pub engine_content: PathBuf,
    /// Of the build, with cooked/ in it.
    pub game_content: PathBuf,
    /// games/<name> of the checkout: its code names assets too.
    pub game_source: PathBuf,
}

pub struct UsedEngineAssets {
    /// The cooked files ("cooked/<hash>.passet") of the engine assets a game can load.
    pub cooked_paths: BTreeSet<String>,
    /// The engine files that the game does not name and that need an asset not listed above.
    pub files_without_assets: BTreeSet<String>,
}

/// The names that start a string: what comments and messages mention does not count.
fn find_quoted_names(text: &[u8]) -> Vec<AssetName<'_>> {
    let mut names = find_asset_names(text, ENGINE_ROOT);
    names.retain(|found| found.before.ends_with(b"\""));
    names
}

/// Whether a name in code is written straight into a path type, as in `MeshPath::new("engine://...")` or, in C++,
/// `MeshPath("engine://...")`: in a plain string, code could still put more text behind it.
fn is_in_path_type(found: &AssetName) -> bool {
    let before = found
        .before
        .strip_suffix(b"\"")
        .unwrap_or(found.before)
        .trim_ascii_end();
    ["Path::new(", "Path(", "PathLiteral("]
        .iter()
        .any(|start| before.ends_with(start.as_bytes()))
}

/// The function that the generated Prefabs.h gives a prefab: "red_door.prefab.json" -> "RedDoor(".
fn prefab_function_call(prefab_path: &str) -> String {
    let name = prefab_path.rsplit('/').next().unwrap_or_default();
    let words = name.strip_suffix(PREFAB_SUFFIX).unwrap_or(name).split('_');
    let mut call = String::new();
    for word in words {
        let mut letters = word.chars();
        call.extend(letters.next().map(|first| first.to_ascii_uppercase()));
        call.push_str(letters.as_str());
    }
    call + "("
}

struct GameFile {
    logical_path: String,
    text: Vec<u8>,
    is_code: bool,
}

fn is_code(path: &str) -> bool {
    [".rs", ".cpp", ".h"]
        .iter()
        .any(|extension| path.ends_with(extension))
}

/// Without the cooked assets, which can be gigabytes.
fn read_game_files(folders: &GameFolders) -> Result<Vec<GameFile>> {
    let source = |alias, directory: &Path, skip_folders| PakSource {
        alias,
        directory: directory.to_owned(),
        skip_folders,
        ..PakSource::default()
    };
    let sources = [
        source("game", &folders.game_content, &["local"]),
        source("source", &folders.game_source, &["content", "tests"]),
    ];
    let mut read = Vec::new();
    for source in &sources {
        for (logical_path, file) in list_pak_files(source)? {
            let is_code = is_code(&logical_path);
            if is_code || logical_path.ends_with(".json") {
                read.push(GameFile {
                    text: files::read_file(&file)?,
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
    let extension = files::lower_extension(Path::new(name));
    is_image_extension(&extension)
        || MODEL_EXTENSIONS.contains(&extension.as_str())
        || is_material_file_name(name)
        || is_water_flow_file_name(name)
        || is_sea_shore_file_name(name)
}

fn is_asset(engine: &ContentFolder, name: &str) -> bool {
    if name.starts_with(EDITOR_CONTENT_PREFIX) {
        return false;
    }
    // Local-only content is on some computers only; packaging refuses it.
    engine.assets().contains(name)
        || (engine.has_file(name) && !is_loaded_only_cooked(name))
        || is_builtin_asset_path(name)
        || name.starts_with(ENGINE_LOCAL_ROOT)
        || engine.models().contains(name)
}

fn check_names(engine: &ContentFolder, files: &[GameFile]) -> Result<()> {
    let mut problems = String::new();
    for file in files {
        for found in find_quoted_names(&file.text) {
            let (path, name) = (&file.logical_path, &found.name);
            if !is_asset(engine, name) {
                problems += &format!("\n  {path}: '{name}' is no asset that games can use");
            } else if file.is_code && !is_in_path_type(&found) {
                problems += &format!("\n  {path}: '{name}' is in a plain string");
            }
        }
    }
    if problems.is_empty() {
        return Ok(());
    }
    Err(Error::new(
        ErrorCode::Refused,
        format!(
            "packaging cannot find these engine assets. Write the whole name, in code straight into its path type \
             (MeshPath::new(\"engine://...\")); only names of the game's own content can be put together \
             (AssetPath::in_game):{problems}"
        ),
    ))
}

fn list_engine_files(engine: &ContentFolder) -> Result<PakFileList> {
    list_pak_files(&PakSource {
        alias: "engine",
        directory: engine.folder.clone(),
        skip_folders: &["local", "cooked", "editor"],
        ..PakSource::default()
    })
}

fn add_names_in_cooked_assets(content: &Path, follower: &mut AssetFollower) -> Result<()> {
    let manifest = load_manifest(&manifest_path_in(&content.join("cooked")))?;
    for cooked_path in list_cooked_paths(&manifest) {
        follower.add_names(&files::read_file(&content.join(cooked_path))?);
    }
    Ok(())
}

/// Prefabs.h names engine prefabs as functions: `prefabs::engine::preview_stage::Floor()`.
fn add_called_prefabs(
    engine_files: &PakFileList,
    files: &[GameFile],
    follower: &mut AssetFollower,
) {
    let codes: Vec<&GameFile> = files
        .iter()
        .filter(|file| file.is_code && memmem::find(&file.text, b"engine::").is_some())
        .collect();
    for path in engine_files
        .keys()
        .filter(|path| path.ends_with(PREFAB_SUFFIX))
    {
        let call = prefab_function_call(path);
        if codes
            .iter()
            .any(|code| memmem::find(&code.text, call.as_bytes()).is_some())
        {
            follower.add(path.clone());
        }
    }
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
        if let Some(asset) = engine.assets().find(&name) {
            if !cooked_paths.contains(cooked_path_of(asset)) {
                return Ok(false);
            }
            continue;
        }
        let text = if let Some(model) = engine.models().find(&name) {
            model.to_compact_text().into_bytes()
        } else if name.ends_with(".json") && engine.has_file(&name) {
            files::read_file(&engine.file_of(&name))?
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
pub fn check_engine_names(folders: &GameFolders) -> Result<()> {
    let engine = ContentFolder::open(ENGINE_ROOT, &folders.engine_content)?;
    check_names(&engine, &read_game_files(folders)?)
}

/// Fails when engine code names a cooked engine asset outside engine/core/src/engine_assets.rs: packages would miss it.
pub fn check_engine_code(engine_content: &Path, engine_source: &Path) -> Result<()> {
    let engine = ContentFolder::open(ENGINE_ROOT, engine_content)?;
    let source = PakSource {
        alias: "engine",
        directory: engine_source.to_owned(),
        skip_folders: &["tests"],
        ..PakSource::default()
    };
    let mut problems = String::new();
    for (logical_path, file) in list_pak_files(&source)? {
        if !is_code(&logical_path)
            || ENGINE_ASSET_LISTS
                .iter()
                .any(|list| logical_path.ends_with(list))
        {
            continue;
        }
        for AssetName { name, .. } in find_quoted_names(&files::read_file(&file)?) {
            if name == ENGINE_ROOT || name.starts_with(EDITOR_CONTENT_PREFIX) {
                continue; // the Editor's content is never packaged
            }
            if engine
                .assets()
                .members()
                .keys()
                .any(|key| key.starts_with(&name))
            {
                problems += &format!("\n  {}: '{name}'", path_text(&file));
            }
        }
    }
    if problems.is_empty() {
        return Ok(());
    }
    Err(Error::new(
        ErrorCode::Refused,
        format!(
            "engine code names cooked engine assets only in engine/core/src/engine_assets.rs, from which game packages \
             take them:{problems}"
        ),
    ))
}

/// Fails like `check_engine_names`.
pub fn find_used_engine_assets(folders: &GameFolders) -> Result<UsedEngineAssets> {
    let engine = ContentFolder::open(ENGINE_ROOT, &folders.engine_content)?;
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
    add_names_in_cooked_assets(&folders.game_content, &mut follower)?;
    add_called_prefabs(&engine_files, &files, &mut follower);
    follower.follow()?;
    let (names, cooked_paths) = follower.into_parts();
    let mut files_without_assets = BTreeSet::new();
    for path in engine_files
        .keys()
        .filter(|path| path.ends_with(".json") && !names.contains(*path))
    {
        if !has_its_assets(&engine, &cooked_paths, path)? {
            files_without_assets.insert(path.clone());
        }
    }
    Ok(UsedEngineAssets {
        cooked_paths,
        files_without_assets,
    })
}
