//! Cooks the source files of a content folder that change while the engine runs, or changed since its last run.

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use std::sync::mpsc::{Receiver, TryRecvError, channel};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use log::warn;
use plana_asset::source_files::{
    MATERIAL_SUFFIX, SIDECAR_SUFFIX, TERRAIN_HEIGHTS_SUFFIX, TERRAIN_LAYERS_SUFFIX, TERRAIN_SUFFIX,
    list_gltf_files, lower_extension,
};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::disk::{FileStamp, normalize, path_text, read_json_file, write_file_atomic};
use plana_platform::folder_watcher::{FolderChanges, FolderWatcher};

use crate::asset_cooking::CookProcess;

/// The sources as they were when what is beside this file was cooked.
const STAMP_FILE: &str = "cooked/source_stamps.json";
/// A program that saves may take the file away for a moment.
const SAVING_TIME: Duration = Duration::from_secs(1);

/// By path in the content folder.
type FileStamps = BTreeMap<String, FileStamp>;

/// Which files of the folder are cooked, by their path in it.
pub type IsCooked = fn(&str) -> bool;

/// One content folder, the game's or the engine's.
pub struct AssetRecooker {
    cooker: PathBuf,
    folder: PathBuf,
    /// "engine://" or "game://", how keys name the folder.
    key_start: &'static str,
    is_cooked: IsCooked,
    watcher: FolderWatcher,
    scan: Scan,
    waiting: BTreeSet<String>,
    cooking: Option<(String, CookProcess)>,
    /// The next run cooks them again.
    failed: BTreeSet<String>,
    cooked_count: u64,
}

/// The files are looked at in the background, since a folder can hold many.
enum Scan {
    Idle(Box<SourceFiles>),
    Running(Receiver<Box<SourceFiles>>),
}

pub struct CookedSource {
    pub key: String,
    pub result: Result<()>,
}

impl AssetRecooker {
    pub fn new(cooker: &Path, folder: &Path, key_start: &'static str, is_cooked: IsCooked) -> Self {
        let folder = normalize(folder);
        // Watched first: a write that comes in between then still shows up as a change.
        let mut watcher = FolderWatcher::default();
        watcher.watch(&folder);
        let last_run = read_stamps(&folder);
        // Without a last run the build cooked them as they are.
        let is_first_run = last_run.is_none();
        let files = SourceFiles {
            known: last_run.unwrap_or_else(|| list_files(&folder)),
            folder: folder.clone(),
            is_cooked,
            stamps_changed: is_first_run,
            changed_sources: BTreeSet::new(),
            missing: BTreeMap::new(),
        };
        let mut recooker = Self {
            cooker: cooker.to_owned(),
            folder,
            key_start,
            is_cooked,
            watcher,
            scan: Scan::Idle(Box::new(files)),
            waiting: BTreeSet::new(),
            cooking: None,
            failed: BTreeSet::new(),
            cooked_count: 0,
        };
        if !is_first_run {
            recooker.look_at(FolderChanges {
                any_file: true,
                ..FolderChanges::default()
            });
        }
        recooker
    }

    /// Cooks one file at a time and returns it when it is done.
    pub fn update(&mut self) -> Option<CookedSource> {
        self.finish_scan();
        self.take_in_scan();
        match &mut self.cooking {
            None => self.start_next_cook(),
            Some((_, process)) => {
                let report = process.take_report()?;
                let (source, _) = self.cooking.take()?;
                self.cooked_count += u64::from(report.is_ok());
                Some(self.finish_source(source, report.map(drop)))
            }
        }
    }

    /// Cooks the files again whose last cook failed: what was wrong may be outside them.
    pub fn retry_failed(&mut self) {
        self.waiting.extend(self.failed.iter().cloned());
    }

    fn look_at(&mut self, changes: FolderChanges) {
        let (sender, receiver) = channel();
        let Scan::Idle(mut files) = std::mem::replace(&mut self.scan, Scan::Running(receiver))
        else {
            unreachable!("one look at the files at a time");
        };
        rayon::spawn(move || {
            files.look_at(changes);
            // The recooker may be gone by now.
            _ = sender.send(files);
        });
    }

    fn finish_scan(&mut self) {
        let Scan::Running(result) = &self.scan else {
            return;
        };
        match result.try_recv() {
            Ok(files) => self.scan = Scan::Idle(files),
            Err(TryRecvError::Empty) => {}
            Err(TryRecvError::Disconnected) => unreachable!("a panic in the scan ends the engine"),
        }
    }

    fn take_in_scan(&mut self) {
        let Scan::Idle(files) = &mut self.scan else {
            return;
        };
        self.waiting.append(&mut files.changed_sources);
        for source in files.take_deleted_sources() {
            warn!(
                "'{}{source}' was deleted: this computer still shows its cooked copy, and another one has none",
                self.key_start
            );
        }
        // While something waits, the next run would not know that it is not cooked yet.
        if self.waiting.is_empty() && self.cooking.is_none() {
            files.keep_stamps(&self.failed);
        }
        let changes = self.watcher.take_changes();
        if !changes.is_empty() {
            self.look_at(changes);
        }
    }

    fn start_next_cook(&mut self) -> Option<CookedSource> {
        let source = self.waiting.pop_first()?;
        let file = self.folder.join(&source);
        if !(self.is_cooked)(&source) || !file.is_file() {
            return None;
        }
        let key = format!("{}{source}", self.key_start);
        match CookProcess::start(&self.cooker, &file, &self.folder.join("cooked"), &key) {
            Ok(process) => {
                self.cooking = Some((source, process));
                None
            }
            Err(error) => Some(self.finish_source(source, Err(error))),
        }
    }

    fn finish_source(&mut self, source: String, result: Result<()>) -> CookedSource {
        let key = format!("{}{source}", self.key_start);
        if result.is_ok() {
            self.failed.remove(&source);
        } else {
            self.failed.insert(source);
        }
        CookedSource { key, result }
    }

    pub fn key_start(&self) -> &'static str {
        self.key_start
    }
    pub fn inspect(&self) -> Json {
        let cooking = self.cooking.as_ref().map(|(source, _)| source.as_str());
        json_object! {
            "Cooking": cooking,
            "Waiting": self.waiting.len() as u64,
            "Cooked": self.cooked_count,
        }
    }
}

struct SourceFiles {
    folder: PathBuf,
    is_cooked: IsCooked,
    known: FileStamps,
    stamps_changed: bool,
    changed_sources: BTreeSet<String>,
    missing: BTreeMap<String, Instant>,
}

impl SourceFiles {
    fn look_at(&mut self, changes: FolderChanges) {
        if changes.any_file {
            let now = list_files(&self.folder);
            for file in self.known.keys().filter(|file| !now.contains_key(*file)) {
                let since = self.missing.entry(file.clone());
                since.or_insert_with(Instant::now);
            }
            for (file, stamp) in now {
                self.look_at_file(file, stamp);
            }
        }
        for changed in changes.files {
            let Ok(file) = changed.strip_prefix(&self.folder) else {
                continue;
            };
            let file = path_text(file);
            if !is_source(&file) {
                continue;
            }
            match FileStamp::read(&changed) {
                Some(stamp) => self.look_at_file(file, stamp),
                None => self.note_missing(&file),
            }
        }
    }

    fn look_at_file(&mut self, file: String, stamp: FileStamp) {
        if self.known.insert(file.clone(), stamp) == Some(stamp) {
            return;
        }
        self.stamps_changed = true;
        self.add_sources_reading(&file);
    }

    /// A folder that is moved away is told by its own name only.
    fn note_missing(&mut self, file_or_folder: &str) {
        let folder_start = format!("{file_or_folder}/");
        for file in self.known.keys() {
            if file == file_or_folder || file.starts_with(&folder_start) {
                let since = self.missing.entry(file.clone());
                since.or_insert_with(Instant::now);
            }
        }
    }

    fn take_deleted_sources(&mut self) -> Vec<String> {
        let mut deleted = Vec::new();
        self.missing.retain(|file, since| {
            if since.elapsed() < SAVING_TIME {
                return true;
            }
            if !self.folder.join(file).exists() {
                self.known.remove(file);
                self.stamps_changed = true;
                if (self.is_cooked)(file) {
                    deleted.push(file.clone());
                }
            }
            false
        });
        deleted
    }

    /// Every source whose cook reads the changed file, itself included.
    fn add_sources_reading(&mut self, changed: &str) {
        if (self.is_cooked)(changed) {
            self.changed_sources.insert(changed.to_owned());
        }
        for suffix in [TERRAIN_HEIGHTS_SUFFIX, TERRAIN_LAYERS_SUFFIX] {
            let terrain = changed.strip_suffix(suffix);
            let terrain = terrain.map(|name| format!("{name}{TERRAIN_SUFFIX}"));
            if let Some(terrain) = terrain.filter(|file| self.known.contains_key(file)) {
                self.changed_sources.insert(terrain);
            }
        }
        for file in self.known.keys() {
            let reads_it = if file.ends_with(MATERIAL_SUFFIX) {
                // Its parent, or the parent of that one, may be the changed file.
                changed.ends_with(MATERIAL_SUFFIX) && has_parent_material(&self.folder.join(file))
            } else {
                (self.is_cooked)(file) && self.reads_beside_itself(file, changed)
            };
            if reads_it {
                self.changed_sources.insert(file.clone());
            }
        }
    }

    fn reads_beside_itself(&self, source: &str, changed: &str) -> bool {
        if changed.strip_suffix(SIDECAR_SUFFIX) == Some(source) {
            return true;
        }
        match lower_extension(Path::new(source)).as_str() {
            ".gltf" => !changed.ends_with(".json") && self.gltf_names(source, changed),
            ".fbx" => fbx_may_read(source, changed),
            _ => false,
        }
    }

    fn gltf_names(&self, gltf: &str, changed: &str) -> bool {
        let folder = Path::new(gltf).parent().unwrap_or(Path::new(""));
        let named = plana_platform::disk::read_file(&self.folder.join(gltf))
            .and_then(|text| list_gltf_files(&text))
            .unwrap_or_default();
        let mut named = named.iter().map(|file| normalize(&folder.join(file)));
        named.any(|file| file == Path::new(changed))
    }

    /// So changes made while nothing runs are found. Without the files whose cook failed, which the next run then takes
    /// for new.
    fn keep_stamps(&mut self, failed: &BTreeSet<String>) {
        if !self.stamps_changed || !self.folder.join("cooked").is_dir() {
            return;
        }
        self.stamps_changed = false;
        let mut stamps = Json::object();
        for (file, stamp) in self
            .known
            .iter()
            .filter(|(file, _)| !failed.contains(*file))
        {
            let time = stamp.write_time.duration_since(UNIX_EPOCH);
            let time_ns = time.unwrap_or_default().as_nanos() as i64;
            stamps.set(
                file,
                json_object! { "Time": time_ns, "Size": stamp.size_bytes },
            );
        }
        let text = stamps.to_compact_text();
        if let Err(error) = write_file_atomic(&self.folder.join(STAMP_FILE), text.as_bytes()) {
            warn!(
                "Changes made while nothing runs will not be cooked: {}",
                error.message
            );
        }
    }
}

fn read_stamps(folder: &Path) -> Option<FileStamps> {
    let root = read_json_file(&folder.join(STAMP_FILE)).ok()?;
    let stamps = root.members().iter().filter_map(|(file, stamp)| {
        let time_ns = u64::try_from(stamp["Time"].as_i64()?).unwrap_or_default();
        let stamp = FileStamp {
            write_time: SystemTime::UNIX_EPOCH + Duration::from_nanos(time_ns),
            size_bytes: stamp["Size"].as_u64()?,
        };
        Some((file.clone(), stamp))
    });
    root.is_object().then(|| stamps.collect())
}

fn is_source(file: &str) -> bool {
    !matches!(file.split('/').next(), Some("cooked" | "local"))
}

fn list_files(root: &Path) -> FileStamps {
    let mut files = FileStamps::new();
    let mut folders = vec![root.to_owned()];
    while let Some(folder) = folders.pop() {
        for entry in std::fs::read_dir(&folder).into_iter().flatten().flatten() {
            let path = entry.path();
            let file = path_text(path.strip_prefix(root).unwrap_or(&path));
            if !is_source(&file) {
                continue;
            }
            // A link leads to what it names.
            let Ok(metadata) = std::fs::metadata(&path) else {
                continue;
            };
            if entry.file_type().is_ok_and(|kind| kind.is_dir()) {
                folders.push(path);
            } else if let Some(stamp) = FileStamp::of(&metadata) {
                files.insert(file, stamp);
            }
        }
    }
    files
}

fn has_parent_material(material: &Path) -> bool {
    read_json_file(material).is_ok_and(|root| root.contains("Parent"))
}

/// An .fbx finds its images by name in its folder and below, so any image there may be one of them.
fn fbx_may_read(fbx: &str, changed: &str) -> bool {
    let extension = lower_extension(Path::new(changed));
    let folder = fbx.rfind('/').map_or("", |end| &fbx[..=end]);
    [".png", ".jpg", ".jpeg", ".tga"].contains(&extension.as_str()) && changed.starts_with(folder)
}
