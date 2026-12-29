//! Cooks a whole content folder: the sources that changed since its last cook, or were never cooked.

use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;
use std::time::{SystemTime, UNIX_EPOCH};

use plana_asset::manifest::is_asset_of_source;
use plana_asset::source_files::{
    SEA_SHORE_SUFFIX, TERRAIN_LAYERS_SUFFIX, TERRAIN_SUFFIX, WATER_FLOW_SUFFIX,
    is_cooked_engine_file, is_cooked_game_file, lower_extension,
};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::hash::hash_bytes64;
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::disk::{
    FileStamp, normalize, path_text, read_file, read_json_file, write_file_atomic,
};
use rayon::prelude::*;

use crate::files::{manifest_path_in, sidecar_path_of, update_manifest};

/// What the last cook read, in the cooked folder.
const RECORD_FILE: &str = "cooked_sources.json";

pub struct ContentCook<'a> {
    pub content: &'a Path,
    /// What the keys of the folder start with: "game://" or "engine://".
    pub key_start: &'a str,
    pub output: &'a Path,
    pub compress_textures: bool,
    pub force: bool,
    /// Leaves what an engine that runs may use: the assets of a source that is gone, which a program that saves may
    /// only have taken away for a moment, and those that another build of the cooker made.
    pub while_running: bool,
}

/// What became of the sources, by their keys.
#[derive(Debug, Default, PartialEq, Eq)]
pub struct ContentCookSummary {
    pub cooked: Vec<String>,
    pub unchanged: usize,
    /// With the error.
    pub failed: BTreeMap<String, String>,
    pub deleted: Vec<String>,
}

impl ContentCookSummary {
    pub fn check(&self) -> Result<()> {
        if self.failed.is_empty() {
            return Ok(());
        }
        let failed = self.failed.len();
        let source_count = failed + self.cooked.len() + self.unchanged;
        let errors: Vec<&str> = self.failed.values().map(String::as_str).collect();
        bail!(
            "{failed} of {source_count} files could not be cooked:\n{}",
            errors.join("\n")
        );
    }
}

/// "game://" for the content folder beside a `plana_project.json`, "engine://" for the engine's.
pub fn key_start_of(content: &Path) -> &'static str {
    let content = std::path::absolute(content).unwrap_or_default();
    let project = content.with_file_name("plana_project.json");
    if project.is_file() {
        "game://"
    } else {
        "engine://"
    }
}

/// `cook` cooks a file to a key and returns the other files it read.
pub fn cook_content(
    options: &ContentCook,
    cook: impl Fn(&Path, &str) -> Result<Vec<String>> + Sync,
) -> Result<ContentCookSummary> {
    let content = &std::path::absolute(options.content)
        .map_err(|error| cannot_read(options.content, &error))?;
    let key_start = options.key_start;
    let is_cooked = match key_start {
        "game://" => is_cooked_game_file,
        "engine://" => is_cooked_engine_file,
        _ => bail!("the keys of a content folder start with game:// or engine://, not {key_start}"),
    };
    let started = SystemTime::now();
    let files = list_files(content)?;
    let (waters, others): (Vec<&String>, Vec<&String>) = files
        .keys()
        .filter(|file| is_cooked(file))
        .partition(|file| file.ends_with(WATER_FLOW_SUFFIX) || file.ends_with(SEA_SHORE_SUFFIX));

    let mut record = Record::read(options)?;
    if options.force || !manifest_path_in(options.output).is_file() {
        record.sources.clear();
    }
    let known = std::mem::take(&mut record.known);
    let is_gone = |source: &String| !files.contains_key(source);
    let gone: Vec<String> = known.into_iter().filter(is_gone).collect();
    // Assets of no known source stay: somebody cooked them on their own.
    update_manifest(options.output, |manifest| {
        if !options.while_running {
            for source in &gone {
                remove_assets_of(manifest, &format!("{key_start}{source}"));
            }
        }
    })?;
    record
        .sources
        .retain(|source, _| files.contains_key(source));
    if options.while_running {
        let still_cooked = gone.iter().cloned();
        let read_nothing = still_cooked.map(|source| (source, ReadFiles::new()));
        record.sources.extend(read_nothing);
    }

    let mut summary = ContentCookSummary::default();
    let mut cook_all = |sources: Vec<&String>, record: &mut Record| {
        let cook_one = |source: &&String| -> Result<ReadFiles> {
            let file = content.join(source);
            let mut read = files_beside(source, &files);
            let other_files = cook(&file, &format!("{key_start}{source}"))?;
            for other in other_files {
                let path = normalize(Path::new(&other));
                let name = path_text(path.strip_prefix(content).unwrap_or(&path));
                // Written during the cook, it may hold more than the cook read.
                let stamp = files
                    .get(&name)
                    .copied()
                    .or_else(|| FileStamp::read(&path).filter(|stamp| stamp.write_time < started));
                read.insert(name, stamp);
            }
            Ok(read)
        };
        let results: Vec<_> = sources.par_iter().map(cook_one).collect();
        for (source, result) in sources.iter().zip(results) {
            let key = format!("{key_start}{source}");
            match result {
                Ok(read) => {
                    record.sources.insert((*source).clone(), read);
                    summary.cooked.push(key);
                }
                Err(error) => {
                    // As one that read nothing, not even the source, it is tried again.
                    record.sources.insert((*source).clone(), ReadFiles::new());
                    summary.failed.insert(key, error.message);
                }
            }
        }
        sources.len()
    };
    let mut tried = cook_all(record.changed_of(content, &others, &files), &mut record);
    // Rivers and shores are baked over cooked models, and only their files say which.
    let changed_waters = if tried > 0 {
        waters.clone()
    } else {
        record.changed_of(content, &waters, &files)
    };
    tried += cook_all(changed_waters, &mut record);

    if tried > 0 || !gone.is_empty() || record.is_of_other_cooker {
        record.write(options.output)?;
    }
    summary.unchanged = others.len() + waters.len() - tried;
    let deleted = gone.iter().map(|source| format!("{key_start}{source}"));
    summary.deleted = deleted.collect();
    Ok(summary)
}

fn remove_assets_of(manifest: &mut Json, source_key: &str) {
    for table in ["assets", "models"] {
        let assets = manifest[table].members_mut();
        assets.retain(|key, _| !is_asset_of_source(key, source_key));
    }
}

/// The files of a content folder by their path in it, as they were before any of them was cooked: a write during the
/// cook counts as a change.
type ListedFiles = BTreeMap<String, FileStamp>;

/// The files one cook read, by their path in the content folder, as they were. `None` for one that it would have read
/// if it existed.
type ReadFiles = BTreeMap<String, Option<FileStamp>>;

struct Record {
    /// Another cooker, or another way to cook, makes other files of the same sources.
    cooker: Cooker,
    sources: BTreeMap<String, ReadFiles>,
    /// The sources of the last cook, whichever cooker did it.
    known: BTreeSet<String>,
    /// The file holds another cooker.
    is_of_other_cooker: bool,
}

impl Record {
    fn read(options: &ContentCook) -> Result<Self> {
        let last = read_json_file(&options.output.join(RECORD_FILE)).unwrap_or_default();
        let last_cooker = Cooker::from_json(&last["cooker"]);
        let cooker = match &last_cooker {
            Some(cooker) if options.while_running => cooker.clone(),
            _ => Cooker::this(options.compress_textures, last_cooker.as_ref())?,
        };
        let is_of_other_cooker = last_cooker.as_ref() != Some(&cooker);
        let mut sources = BTreeMap::new();
        let known = last["sources"].members().keys().cloned().collect();
        if last_cooker.is_some_and(|last| last.makes_the_same(&cooker)) {
            for (source, files) in last["sources"].members() {
                let files = files.members().iter();
                let files = files.map(|(file, stamp)| (file.clone(), stamp_from_json(stamp)));
                sources.insert(source.clone(), files.collect());
            }
        }
        Ok(Self {
            cooker,
            sources,
            known,
            is_of_other_cooker,
        })
    }

    /// Whether the last cook of the source read the files as they are now.
    fn holds(&self, content: &Path, source: &str, files: &ListedFiles) -> bool {
        self.sources.get(source).is_some_and(|read| {
            let is_same = |(file, stamp): (&String, &Option<FileStamp>)| {
                let listed = files.get(file).copied();
                listed.or_else(|| FileStamp::read(&content.join(file))) == *stamp
            };
            let beside = files_beside(source, files);
            read.iter().all(is_same) && beside.keys().all(|file| read.contains_key(file))
        })
    }

    fn changed_of<'a>(
        &self,
        content: &Path,
        sources: &[&'a String],
        files: &ListedFiles,
    ) -> Vec<&'a String> {
        let sources = sources.iter().copied();
        sources
            .filter(|source| !self.holds(content, source, files))
            .collect()
    }

    fn write(&self, output: &Path) -> Result<()> {
        let mut sources = Json::object();
        for (source, read) in &self.sources {
            let mut files = Json::object();
            for (file, stamp) in read {
                files.set(file, stamp.as_ref().map_or(Json::Null, stamp_to_json));
            }
            sources.set(source, files);
        }
        let record = json_object! { "cooker": self.cooker.to_json(), "sources": sources };
        let text = record.to_compact_text();
        write_file_atomic(&output.join(RECORD_FILE), text.as_bytes())
    }
}

/// A build of this program, and how it cooks.
#[derive(Clone, PartialEq, Eq)]
struct Cooker {
    program_hash: String,
    /// As long as it stays the same, the program is not read to hash it again.
    program: Option<FileStamp>,
    compresses_textures: bool,
}

impl Cooker {
    fn this(compresses_textures: bool, last: Option<&Self>) -> Result<Self> {
        let path = std::env::current_exe().unwrap_or_default();
        let program = FileStamp::read(&path);
        let known = last.filter(|last| last.program == program && program.is_some());
        let program_hash = match known {
            Some(last) => last.program_hash.clone(),
            None => format!("{:016x}", hash_bytes64(&read_file(&path)?)),
        };
        Ok(Self {
            program_hash,
            program,
            compresses_textures,
        })
    }

    fn makes_the_same(&self, other: &Self) -> bool {
        self.program_hash == other.program_hash
            && self.compresses_textures == other.compresses_textures
    }

    fn to_json(&self) -> Json {
        json_object! {
            "program_hash": self.program_hash.clone(),
            "program": self.program.as_ref().map_or(Json::Null, stamp_to_json),
            "compresses_textures": self.compresses_textures,
        }
    }
    fn from_json(cooker: &Json) -> Option<Self> {
        Some(Self {
            program_hash: cooker["program_hash"].as_str()?.to_owned(),
            program: stamp_from_json(&cooker["program"]),
            compresses_textures: cooker["compresses_textures"].as_bool()?,
        })
    }
}

fn stamp_to_json(stamp: &FileStamp) -> Json {
    let time = stamp.write_time.duration_since(UNIX_EPOCH);
    let time_ns = time.unwrap_or_default().as_nanos() as i64;
    json_object! { "time": time_ns, "size": stamp.size_bytes }
}

fn stamp_from_json(stamp: &Json) -> Option<FileStamp> {
    let time_ns = stamp["time"].as_u64()?;
    Some(FileStamp {
        write_time: UNIX_EPOCH + std::time::Duration::from_nanos(time_ns),
        size_bytes: stamp["size"].as_u64()?,
    })
}

/// The source and what its cook reads, or would read, beside it. The cook itself tells the files that the source names.
fn files_beside(source: &str, files: &ListedFiles) -> ReadFiles {
    let mut beside = vec![
        source.to_owned(),
        path_text(&sidecar_path_of(Path::new(source))),
    ];
    if let Some(terrain) = source.strip_suffix(TERRAIN_SUFFIX) {
        beside.push(format!("{terrain}{TERRAIN_LAYERS_SUFFIX}"));
    }
    if lower_extension(Path::new(source)) == ".fbx" {
        // It finds its images by name in its folder and below, so any image there may be one of them.
        let folder = source.rfind('/').map_or("", |end| &source[..=end]);
        let images = files.keys().filter(|file| {
            let extension = lower_extension(Path::new(file));
            let is_image = [".png", ".jpg", ".jpeg", ".tga"].contains(&extension.as_str());
            is_image && file.starts_with(folder)
        });
        beside.extend(images.cloned());
    }
    let stamped = beside.into_iter().map(|file| {
        let stamp = files.get(&file).copied();
        (file, stamp)
    });
    stamped.collect()
}

/// By their path in the folder, without local-only and cooked files.
fn list_files(content: &Path) -> Result<ListedFiles> {
    let mut files = ListedFiles::new();
    let mut folders = vec![content.to_owned()];
    while let Some(folder) = folders.pop() {
        for entry in std::fs::read_dir(&folder).map_err(|error| cannot_read(&folder, &error))? {
            let entry = entry.map_err(|error| cannot_read(&folder, &error))?;
            let path = entry.path();
            let name = path_text(path.strip_prefix(content).unwrap_or(&path));
            // Windows lists files with their stamps. What a link leads to has to be asked for.
            let listed = entry.metadata().ok().filter(|file| !file.is_symlink());
            let stamp = listed.map_or_else(|| FileStamp::read(&path), |file| FileStamp::of(&file));
            if let Some(stamp) = stamp {
                files.insert(name, stamp);
            } else if path.is_dir() && name != "cooked" && name != "local" {
                folders.push(path);
            }
        }
    }
    Ok(files)
}

fn cannot_read(folder: &Path, error: &std::io::Error) -> Error {
    let message = format!("cannot read the folder {}: {error}", path_text(folder));
    Error::new(ErrorCode::IoFailed, message)
}
