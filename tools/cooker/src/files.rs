//! Reads sources; writes cooked files and the manifest.

use std::collections::{BTreeMap, BTreeSet};
use std::ffi::OsString;
use std::fs::{self, File};
use std::io::Read;
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

use crate::format::{AssetKind, ContainerHeader, Cooked, MANIFEST_SCHEMA_VERSION, SCHEMA_VERSION};
use plana_asset::manifest::check_asset_key;
use plana_asset::source_files::SIDECAR_SUFFIX;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::hash::hash_string64;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::{read_object, read_object_allowing_unknown};
use plana_core::reflect::NamedEnum;
use plana_core::uuid::Uuid;
use plana_platform::disk::{ExclusiveFileLock, path_text, read_file, real_path, write_file_atomic};
use plana_platform::pak::PakSource;

/// A cooked file that the manifest no longer lists stays this long, for running engines that still read it.
pub const MIN_UNLISTED_AGE: Duration = Duration::from_hours(1);

pub fn file_name_text(path: &Path) -> String {
    path.file_name()
        .unwrap_or_default()
        .to_string_lossy()
        .into_owned()
}

pub fn with_suffix(path: &Path, suffix: &str) -> PathBuf {
    let mut name: OsString = path.into();
    name.push(suffix);
    name.into()
}

/// The key that was asked for, or "engine://<folder>/<file name>".
pub fn choose_key(asked: Option<&str>, folder: &str, source: &Path) -> Result<String> {
    let key = match asked {
        Some(key) => key.to_owned(),
        None => format!("engine://{folder}/{}", file_name_text(source)),
    };
    check_asset_key(&key)?;
    Ok(key)
}

/// The start of the keys of a cooked model.
pub fn choose_model_prefix(asked: Option<&str>, model: &Path) -> Result<String> {
    let prefix = choose_key(asked, "models", model)?;
    Ok(prefix.trim_end_matches('/').to_owned())
}

/// `<file>.cook.json` beside a model or an image: what its cook needs that the file does not say.
pub fn sidecar_path_of(source: &Path) -> PathBuf {
    with_suffix(source, SIDECAR_SUFFIX)
}

fn folder_of(path: &Path) -> &Path {
    path.parent()
        .filter(|folder| !folder.as_os_str().is_empty())
        .unwrap_or(Path::new("."))
}

/// Nothing when `source` has no sidecar. Fails when a sidecar in its folder is named after no file, since no cook
/// reads it.
pub fn read_sidecar_of(source: &Path) -> Result<Option<Vec<u8>>> {
    for entry in fs::read_dir(folder_of(source))
        .into_iter()
        .flatten()
        .flatten()
    {
        let path = entry.path();
        let file = file_name_text(&path);
        let Some(described) = file.strip_suffix(SIDECAR_SUFFIX) else {
            continue;
        };
        if !path.with_file_name(described).exists() {
            return Err(Error::new(
                ErrorCode::NotFound,
                format!(
                    "'{}' describes the file '{described}', which is not beside it. Name it after the whole file, such \
                     as hero.glb{SIDECAR_SUFFIX} (scripts/content/migrate_scenes.py renames old ones)",
                    path_text(&path)
                ),
            ));
        }
    }
    let sidecar = sidecar_path_of(source);
    if sidecar.exists() {
        read_file(&sidecar).map(Some)
    } else {
        Ok(None)
    }
}

pub fn files_under(alias: &str, folder: &Path, skip_folders: &[&str]) -> PakSource {
    PakSource {
        alias: alias.to_owned(),
        folder: folder.to_owned(),
        skip_folders: skip_folders.iter().map(|&name| name.to_owned()).collect(),
        ..PakSource::default()
    }
}

/// What the meshes or clips of a model are called in their keys: their own names, as far as a key can hold them, so
/// that a key stays with its mesh when the model is exported again. A second one of a name gets a number.
pub fn name_parts<'a>(
    names: impl Iterator<Item = &'a str>,
    name_unnamed: impl Fn(usize) -> String,
) -> Vec<String> {
    let keep = |character: char| match character {
        ' ' | '.' => Some('_'),
        '_' | '-' => Some(character),
        _ => character.is_ascii_alphanumeric().then_some(character),
    };
    let mut copies: BTreeMap<String, u32> = BTreeMap::new();
    let name_part = |(index, name): (usize, &str)| {
        let mut wanted: String = name.chars().filter_map(keep).collect();
        if wanted.is_empty() {
            wanted = name_unnamed(index);
        }
        let mut chosen = wanted.clone();
        while copies.contains_key(&chosen) {
            let count = copies.entry(wanted.clone()).or_insert(0);
            *count += 1;
            chosen = format!("{wanted}_{count}");
        }
        copies.insert(chosen.clone(), 0);
        chosen
    };
    names.enumerate().map(name_part).collect()
}

pub fn cooked_mesh_keys<'a>(
    model_prefix: &str,
    names: impl Iterator<Item = &'a str>,
) -> Vec<String> {
    let names = name_parts(names, |index| index.to_string()).into_iter();
    names
        .map(|name| format!("{model_prefix}/mesh_{name}"))
        .collect()
}

pub fn cooked_file_name(content_hash: Uuid) -> String {
    format!("{content_hash}.passet")
}

/// The time of a cooked file that the manifest does not list says when it was last needed.
pub fn mark_as_needed_now(file: &Path) -> bool {
    File::options()
        .write(true)
        .open(file)
        .is_ok_and(|file| file.set_modified(SystemTime::now()).is_ok())
}

fn is_older_than(file: &Path, age: Duration) -> bool {
    let modified = fs::metadata(file).and_then(|metadata| metadata.modified());
    modified.is_ok_and(|time| time.elapsed().is_ok_and(|elapsed| elapsed > age))
}

/// "<content hash>.passet", also with what `write_file_atomic` adds until such a file is whole.
fn is_name_of_cooked_file(name: &str) -> bool {
    let hash = name.split_once(".passet").map(|(hash, _)| hash);
    hash.is_some_and(|hash| hash.len() == 36 && Uuid::parse(hash).is_some())
}

/// For the holder of the manifest's lock. A file that is in use on Windows stays until the next time.
fn remove_old_unlisted_files(output: &Path, listed: &BTreeSet<String>) {
    let is_old = |file: &PathBuf| {
        let name = file_name_text(file);
        is_name_of_cooked_file(&name)
            && !listed.contains(&format!("cooked/{name}"))
            && is_older_than(file, MIN_UNLISTED_AGE)
    };
    let files = fs::read_dir(output)
        .into_iter()
        .flatten()
        .flatten()
        .map(|entry| entry.path());
    let old: Vec<PathBuf> = files.filter(is_old).collect();
    let removed_count = old
        .iter()
        .filter(|file| fs::remove_file(file).is_ok())
        .count();
    if removed_count > 0 {
        log::info!(
            "Removed {removed_count} old cooked files from {}",
            path_text(output)
        );
    }
}

/// Returns whether a file of the same size was already there, which stays unless `force` is set.
pub fn write_cooked_file(output: &Path, cooked: &Cooked, force: bool) -> Result<bool> {
    let path = output.join(cooked_file_name(cooked.hash));
    if !force
        && fs::metadata(&path).is_ok_and(|metadata| metadata.len() == cooked.bytes.len() as u64)
    {
        if !is_older_than(&path, MIN_UNLISTED_AGE / 2) {
            return Ok(true);
        }
        // Another cooker could be about to remove it.
        let _lock = ExclusiveFileLock::acquire(&manifest_lock_file(output))
            .context("failed locking manifest")?;
        if mark_as_needed_now(&path) {
            return Ok(true);
        }
    }
    write_file_atomic(&path, &cooked.bytes)?;
    Ok(false)
}

pub fn manifest_path_in(output: &Path) -> PathBuf {
    output.join("asset_manifest.json")
}

pub fn load_manifest(file: &Path) -> Result<Json> {
    let empty = json_object! {
        "schema_version": MANIFEST_SCHEMA_VERSION, "assets": Json::object(), "models": Json::object(),
    };
    if !file.is_file() {
        return Ok(empty);
    }
    let parsed = Json::parse(&read_file(file)?).context(format_args!(
        "'{}' is not valid JSON; delete its folder and cook again",
        path_text(file)
    ))?;
    // Another version may hold other keys, so it is read before the rest.
    let schema_version = read_object_allowing_unknown(&parsed, "asset manifest", |manifest| {
        manifest.get_or("schema_version", 0_u32)
    })?;
    if schema_version != MANIFEST_SCHEMA_VERSION {
        log::warn!(
            "'{}' has schema version {schema_version} instead of {MANIFEST_SCHEMA_VERSION}; it starts empty and every \
             asset has to be cooked again",
            path_text(file)
        );
        return Ok(empty);
    }
    read_object(&parsed, "asset manifest", |manifest| {
        manifest.skip("schema_version");
        for table in ["assets", "models"] {
            if manifest.find(table).is_some_and(|value| !value.is_object()) {
                return Err(manifest.error(table, "must be an object"));
            }
        }
        Ok(())
    })?;
    let mut manifest = parsed;
    for table in ["assets", "models"] {
        manifest[table].members_mut();
    }
    Ok(manifest)
}

pub fn manifest_asset_entry(content_hash: Uuid, kind: AssetKind) -> Json {
    json_object! {
        "cooked_path": format!("cooked/{}", cooked_file_name(content_hash)),
        "content_hash": content_hash.to_string(),
        "kind": kind.name(),
    }
}

/// "cooked/<file>" of an entry in the manifest's "Assets".
pub fn cooked_path_of(manifest_asset: &Json) -> &str {
    manifest_asset
        .as_str()
        .unwrap_or_else(|| manifest_asset.str_or("cooked_path", ""))
}

/// The cooked path of every asset in the manifest.
pub fn list_cooked_paths(manifest: &Json) -> BTreeSet<String> {
    manifest["assets"]
        .members()
        .values()
        .map(|asset| cooked_path_of(asset).to_owned())
        .collect()
}

pub fn manifest_lock_file(output: &Path) -> PathBuf {
    // In the temporary folder: everything inside a cooked directory ships with the game.
    let folder = real_path(&std::path::absolute(output).unwrap_or_else(|_| output.to_owned()));
    std::env::temp_dir().join(format!(
        "plana_cook_{:016x}.lock",
        hash_string64(&path_text(&folder))
    ))
}

/// The only way to change the manifest: reads it, applies the change and writes it while no other cooker process can.
pub fn update_manifest(output: &Path, change: impl FnOnce(&mut Json)) -> Result<()> {
    let _lock = ExclusiveFileLock::acquire(&manifest_lock_file(output))
        .context("failed locking manifest")?;
    let file = manifest_path_in(output);
    let mut manifest = load_manifest(&file).context("failed reading manifest")?;
    let listed_before = list_cooked_paths(&manifest);
    change(&mut manifest);
    let text = manifest.to_canonical_text();
    // A running engine reads the manifest again whenever the file changes.
    if !read_file(&file).is_ok_and(|current| current == text.as_bytes()) {
        write_file_atomic(&file, text.as_bytes()).context("failed writing manifest")?;
    }

    let listed = list_cooked_paths(&manifest);
    for path in listed_before.difference(&listed) {
        mark_as_needed_now(&output.join(Path::new(path).file_name().unwrap_or_default()));
    }
    // The time of the lock file says when old files were last removed.
    let lock_file = manifest_lock_file(output);
    if is_older_than(&lock_file, MIN_UNLISTED_AGE) && mark_as_needed_now(&lock_file) {
        remove_old_unlisted_files(output, &listed);
    }
    Ok(())
}

#[derive(Default)]
pub struct CookedFile {
    pub skipped_up_to_date: bool,
    pub cooked_path: String,
    pub manifest_path: String,
}

pub fn write_cooked_asset(
    output: &Path,
    key: &str,
    kind: AssetKind,
    cooked: &Cooked,
    force: bool,
) -> Result<CookedFile> {
    let skipped_up_to_date =
        write_cooked_file(output, cooked, force).context("failed writing cooked file")?;
    update_manifest(output, |manifest| {
        manifest["assets"].set(key, manifest_asset_entry(cooked.hash, kind));
    })?;
    Ok(CookedFile {
        skipped_up_to_date,
        cooked_path: format!("cooked/{}", cooked_file_name(cooked.hash)),
        manifest_path: path_text(&manifest_path_in(output)),
    })
}

/// The cooked file already made from this source, for cooks too slow to repeat only to find the same bytes.
pub fn find_cooked_path_made_from(
    output: &Path,
    key: &str,
    kind: AssetKind,
    source_hash: Uuid,
) -> Option<String> {
    let manifest = load_manifest(&manifest_path_in(output)).ok()?;
    let cooked_path = manifest["assets"][key]["cooked_path"].as_str()?.to_owned();
    let mut header = [0; size_of::<ContainerHeader>()];
    File::open(output.join(Path::new(&cooked_path).file_name()?))
        .ok()?
        .read_exact(&mut header)
        .ok()?;
    let header: ContainerHeader = bytemuck::pod_read_unaligned(&header);
    let is_same = header.schema_version == SCHEMA_VERSION
        && header.kind == kind as u8
        && header.source_hash == [source_hash.high, source_hash.low];
    is_same.then_some(cooked_path)
}
