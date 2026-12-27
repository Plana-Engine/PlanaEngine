//! Reads sources; writes cooked files, the manifest and what a build system reads.

use std::collections::BTreeSet;
use std::ffi::OsString;
use std::fs::{self, File};
use std::io::Read;
use std::path::{Component, Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, SystemTime};

use crate::format::{AssetKind, ContainerHeader, Cooked, MANIFEST_SCHEMA_VERSION};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::JsonObjectReader;
use plana_core::reflect::NamedEnum;
use plana_core::uuid::{Uuid, hash_string64};

pub const MODEL_EXTENSIONS: [&str; 4] = [".gltf", ".glb", ".vrm", ".fbx"];
const SIDECAR_SUFFIX: &str = ".cook.json";
/// A cooked file that the manifest no longer lists stays this long, for running engines that still read it.
pub const MIN_UNLISTED_AGE: Duration = Duration::from_hours(1);

/// The path as text with forward slashes, as the reports and the manifest name it.
pub fn path_text(path: &Path) -> String {
    let text = path.to_string_lossy();
    if cfg!(windows) {
        text.replace('\\', "/")
    } else {
        text.into_owned()
    }
}

pub fn file_name_text(path: &Path) -> String {
    path.file_name()
        .unwrap_or_default()
        .to_string_lossy()
        .into_owned()
}

/// The path without `.` and without the `..` that follow a folder's name.
pub fn normalized(path: &Path) -> PathBuf {
    let mut out = PathBuf::new();
    for part in path.components() {
        match part {
            Component::CurDir => {}
            Component::ParentDir
                if matches!(out.components().next_back(), Some(Component::Normal(_))) =>
            {
                out.pop();
            }
            Component::ParentDir
                if matches!(out.components().next_back(), Some(Component::RootDir)) => {}
            _ => out.push(part),
        }
    }
    if out.as_os_str().is_empty() {
        PathBuf::from(".")
    } else {
        out
    }
}

/// ".glb" for "Hero.GLB"; empty when the name has none.
pub fn lower_extension(path: &Path) -> String {
    path.extension()
        .map(|extension| format!(".{}", extension.to_string_lossy().to_ascii_lowercase()))
        .unwrap_or_default()
}

pub fn with_suffix(path: &Path, suffix: &str) -> PathBuf {
    let mut name: OsString = path.into();
    name.push(suffix);
    name.into()
}

fn io_failure(path: &Path, what: &str, error: &std::io::Error) -> Error {
    Error::new(
        ErrorCode::IoFailed,
        format!("'{}' {what}: {error}", path_text(path)),
    )
}

pub fn read_file(path: &Path) -> Result<Vec<u8>> {
    fs::read(path).map_err(|error| io_failure(path, "cannot be read", &error))
}

/// The target is never removed first, so a failure leaves the old file as it was.
pub fn write_file_atomic(target: &Path, bytes: &[u8]) -> Result<()> {
    static COUNTER: AtomicU64 = AtomicU64::new(1);
    if let Some(folder) = target
        .parent()
        .filter(|folder| !folder.as_os_str().is_empty())
    {
        fs::create_dir_all(folder)
            .map_err(|error| io_failure(folder, "cannot be created", &error))?;
    }
    let sequence = COUNTER.fetch_add(1, Ordering::Relaxed);
    let temporary = with_suffix(target, &format!(".tmp.{}.{sequence}", std::process::id()));
    let result = fs::write(&temporary, bytes)
        .map_err(|error| io_failure(&temporary, "cannot be written", &error))
        .and_then(|()| {
            fs::rename(&temporary, target)
                .map_err(|error| io_failure(target, "cannot be replaced", &error))
        });
    if result.is_err() {
        // The error that is reported is the write's; a file that cannot be removed either adds nothing to it.
        let _ = fs::remove_file(&temporary);
    }
    result
}

pub fn has_content_root(key: &str) -> bool {
    let after_root = key
        .strip_prefix("engine://")
        .or_else(|| key.strip_prefix("game://"));
    after_root.is_some_and(|rest| !rest.is_empty()) && !key.contains('\\')
}

pub fn check_content_root(key: &str) -> Result<()> {
    if has_content_root(key) {
        return Ok(());
    }
    Err(Error::invalid(format!(
        "asset key '{key}' must name its content root, e.g. 'engine://models/<file>' or 'game://models/<file>'"
    )))
}

/// The start of the keys of a cooked model: `requested` without trailing slashes, or "engine://models/<file name>".
pub fn resolve_model_prefix(requested: &str, model: &Path) -> String {
    let prefix = if requested.is_empty() {
        format!("engine://models/{}", file_name_text(model))
    } else {
        requested.to_owned()
    };
    prefix.trim_end_matches('/').to_owned()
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

pub fn cooked_mesh_key(model_prefix: &str, mesh_index: usize) -> String {
    format!("{model_prefix}/mesh_{mesh_index}")
}

pub fn cooked_file_name(content_hash: Uuid) -> String {
    format!("{content_hash}.passet")
}

/// The time of a cooked file that the manifest does not list says when it was last needed.
fn mark_as_needed_now(file: &Path) -> bool {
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
        let _lock = lock_manifest_of(output).context("failed locking manifest")?;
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
        "SchemaVersion": MANIFEST_SCHEMA_VERSION, "Assets": Json::object(), "Models": Json::object(),
    };
    if !file.is_file() {
        return Ok(empty);
    }
    let parsed = Json::parse(&read_file(file)?).context(format_args!(
        "'{}' is not valid JSON; delete its folder and cook again",
        path_text(file)
    ))?;
    let mut reader = JsonObjectReader::new(&parsed, "asset manifest");
    let mut schema_version = 0_u32;
    reader.read("SchemaVersion", &mut schema_version);
    if !reader.has_error() && schema_version != MANIFEST_SCHEMA_VERSION {
        log::warn!(
            "'{}' has schema version {schema_version} instead of {MANIFEST_SCHEMA_VERSION}; it starts empty and every \
             asset has to be cooked again",
            path_text(file)
        );
        return Ok(empty);
    }
    for table in ["Assets", "Models"] {
        if reader.find(table).is_some_and(|value| !value.is_object()) {
            reader.fail(table, "must be an object");
        }
    }
    reader.finish()?;
    let mut manifest = parsed;
    for table in ["Assets", "Models"] {
        manifest.entry(table).members_mut();
    }
    Ok(manifest)
}

pub fn manifest_asset_entry(content_hash: Uuid, kind: AssetKind) -> Json {
    json_object! {
        "CookedPath": format!("cooked/{}", cooked_file_name(content_hash)),
        "ContentHash": content_hash.to_string(),
        "Kind": kind.name(),
    }
}

/// "cooked/<file>" of an entry in the manifest's "Assets".
pub fn cooked_path_of(manifest_asset: &Json) -> &str {
    manifest_asset
        .as_str()
        .unwrap_or_else(|| manifest_asset.str_or("CookedPath", ""))
}

/// The cooked path of every asset in the manifest.
pub fn list_cooked_paths(manifest: &Json) -> BTreeSet<String> {
    manifest
        .get("Assets")
        .members()
        .values()
        .map(|asset| cooked_path_of(asset).to_owned())
        .collect()
}

pub fn manifest_lock_file(output: &Path) -> PathBuf {
    // In the temporary folder: everything inside a cooked directory ships with the game.
    let mut missing = Vec::new();
    let mut existing = std::path::absolute(output).unwrap_or_else(|_| output.to_owned());
    let mut folder = loop {
        if let Ok(canonical) = existing.canonicalize() {
            break canonical;
        }
        missing.extend(existing.file_name().map(ToOwned::to_owned));
        if !existing.pop() {
            break existing;
        }
    };
    folder.extend(missing.iter().rev());
    std::env::temp_dir().join(format!(
        "plana_cook_{:016x}.lock",
        hash_string64(&path_text(&folder))
    ))
}

/// Holds the lock until it is dropped.
fn lock_manifest_of(output: &Path) -> Result<File> {
    let path = manifest_lock_file(output);
    let file = File::options()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .open(&path)
        .map_err(|error| io_failure(&path, "cannot be opened", &error))?;
    file.lock()
        .map_err(|error| io_failure(&path, "cannot be locked", &error))?;
    Ok(file)
}

/// The only way to change the manifest: reads it, applies the change and writes it while no other cooker process can.
pub fn update_manifest(output: &Path, change: impl FnOnce(&mut Json)) -> Result<()> {
    let _lock = lock_manifest_of(output).context("failed locking manifest")?;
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

/// What a build system reads after a cook: the empty file `stamp`, and `<stamp>.d`, a Makefile rule that names the
/// files the cook read.
pub fn write_cook_stamp(stamp: &Path, source_files: &[String]) -> Result<()> {
    let escaped = |path: &str| {
        path.replace(' ', "\\ ")
            .replace('#', "\\#")
            .replace('$', "$$")
    };
    let mut rule = escaped(&path_text(stamp)) + ":";
    for file in source_files {
        rule += " \\\n  ";
        rule += &escaped(file);
    }
    rule += "\n";
    write_file_atomic(&with_suffix(stamp, ".d"), rule.as_bytes())?;
    write_file_atomic(stamp, &[])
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
        manifest
            .entry("Assets")
            .set(key, manifest_asset_entry(cooked.hash, kind));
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
    let cooked_path = manifest
        .get("Assets")
        .get(key)
        .get("CookedPath")
        .as_str()?
        .to_owned();
    let mut header = [0; size_of::<ContainerHeader>()];
    File::open(output.join(Path::new(&cooked_path).file_name()?))
        .ok()?
        .read_exact(&mut header)
        .ok()?;
    let header: ContainerHeader = bytemuck::pod_read_unaligned(&header);
    (header.kind == kind as u8 && header.source_hash == [source_hash.high, source_hash.low])
        .then_some(cooked_path)
}
