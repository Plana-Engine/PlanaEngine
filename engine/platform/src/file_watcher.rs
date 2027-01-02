//! Tells when the content of single files changed.

mod versions;

use std::collections::{BTreeMap, BTreeSet};
use std::hash::{DefaultHasher, Hash as _, Hasher as _};
use std::path::{Path, PathBuf};

use plana_core::blocking;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;

use crate::disk::{FileStamp, path_text, read_file};
use crate::folder_watcher::FolderWatcher;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FileChange {
    pub content_path: String,
    pub disk_path: PathBuf,
    /// Counts the changes of this file.
    pub revision: u64,
    /// `None` when the file is gone. That is told once, and the content again when the file is back.
    pub content: Option<Vec<u8>>,
}

struct WatchedFile {
    disk_path: PathBuf,
    version: Option<versions::Version>,
    last_stamp: FileStamp,
    last_hash: u64,
    content_reads: u64,
    revision: u64,
    could_not_be_read: bool,
    missing_polls: u32,
}

/// Many programs save by replacing the file, so for a moment there is none.
const POLLS_UNTIL_REMOVED: u32 = 3;

#[derive(Clone, Copy, PartialEq)]
enum Scan {
    Notices,
    Poll,
    Full,
}

/// Without its folder, which several paths can reach, and without the letter case, which Windows ignores.
fn name_of(file: &Path) -> String {
    let name = file.file_name().unwrap_or_default();
    name.to_string_lossy().to_ascii_lowercase()
}

fn hash_of(content: &[u8]) -> u64 {
    let mut hasher = DefaultHasher::new();
    content.hash(&mut hasher);
    hasher.finish()
}

/// Whose new files are told too.
struct GrowingFolder {
    /// With a `/` at the end.
    content_path: String,
    disk_path: PathBuf,
    suffix: String,
}

#[derive(Default)]
pub struct FileWatcher {
    folders: FolderWatcher,
    growing_folders: Vec<GrowingFolder>,
    /// By content path.
    files: BTreeMap<String, WatchedFile>,
    change_count: u64,
}

impl FileWatcher {
    /// One watch for all files below, instead of one for the folder of each file.
    pub fn watch_folder(&mut self, folder: &Path) {
        self.folders.watch(folder);
    }

    pub fn watch_file(&mut self, content_path: &str, disk_path: &Path) -> Result<()> {
        self.read_and_watch(content_path, disk_path).map(drop)
    }

    fn read_and_watch(&mut self, content_path: &str, disk_path: &Path) -> Result<Vec<u8>> {
        // The folder is watched and the stamp read first: a write that comes in between still shows up as a change.
        if let Some(folder) = disk_path.parent()
            && !self.folders.is_watching(disk_path)
            && folder.is_dir()
        {
            self.folders.watch(folder);
        }
        let last_stamp = FileStamp::read(disk_path).ok_or_else(|| {
            let message = format!("'{}' is not a file", path_text(disk_path));
            Error::not_found(message)
        })?;
        let content = read_file(disk_path)?;
        let known = self.files.get(content_path);
        let file = WatchedFile {
            disk_path: disk_path.to_owned(),
            version: None,
            last_stamp,
            last_hash: hash_of(&content),
            content_reads: known.map_or(1, |known| known.content_reads + 1),
            revision: known.map_or(0, |known| known.revision),
            could_not_be_read: false,
            missing_polls: 0,
        };
        self.files.insert(content_path.to_owned(), file);
        Ok(content)
    }

    /// From now on a file that comes into the folder is watched, and told as changed. The folder need not be there yet.
    pub fn watch_new_files(&mut self, content_folder: &str, disk_folder: &Path, suffix: &str) {
        if let Some(around) = disk_folder.parent()
            && !self.folders.is_watching(disk_folder)
            && around.is_dir()
        {
            self.folders.watch(around);
        }
        self.growing_folders.push(GrowingFolder {
            content_path: content_folder.to_owned(),
            disk_path: disk_folder.to_owned(),
            suffix: suffix.to_owned(),
        });
    }

    /// Those of the growing folders of which `may_have_new` is true.
    fn find_new_files(&mut self, may_have_new: impl Fn(&Path) -> bool) -> Vec<FileChange> {
        let mut found = Vec::new();
        for folder in &self.growing_folders {
            if !may_have_new(&folder.disk_path) {
                continue;
            }
            let entries = folder.disk_path.read_dir().into_iter().flatten().flatten();
            for name in entries.map(|entry| entry.file_name().to_string_lossy().into_owned()) {
                let content_path = format!("{}{name}", folder.content_path);
                if name.ends_with(&folder.suffix) && !self.files.contains_key(&content_path) {
                    found.push((content_path, folder.disk_path.join(name)));
                }
            }
        }
        found.sort();
        let mut changes = Vec::new();
        for (content_path, disk_path) in found {
            // One that cannot be read yet is found again.
            if let Ok(content) = self.read_and_watch(&content_path, &disk_path) {
                changes.push(self.files[&content_path].change(&content_path, Some(content)));
            }
        }
        changes
    }

    pub fn is_watching(&self, content_path: &str) -> bool {
        self.files.contains_key(content_path)
    }
    pub fn unwatch_file(&mut self, content_path: &str) {
        self.files.remove(content_path);
    }
    /// The files of the folder, and new ones.
    pub fn unwatch_folder(&mut self, content_folder: &str) {
        self.growing_folders
            .retain(|folder| folder.content_path != content_folder);
        self.files
            .retain(|path, _| !path.starts_with(content_folder));
    }
    pub fn watched_count(&self) -> usize {
        self.files.len()
    }

    pub fn take_changes(&mut self) -> Vec<FileChange> {
        self.look_for_changes(Scan::Notices)
    }
    /// Also check for writes that have not reached the notification queue yet.
    pub fn poll_changes(&mut self) -> Vec<FileChange> {
        self.look_for_changes(Scan::Poll)
    }
    /// Reads every file, also those of which the system told nothing.
    pub fn read_all_for_changes(&mut self) -> Vec<FileChange> {
        self.look_for_changes(Scan::Full)
    }

    fn look_for_changes(&mut self, scan: Scan) -> Vec<FileChange> {
        let told = self.folders.take_changes();
        let changed_names: BTreeSet<_> = told.files.iter().map(|file| name_of(file)).collect();
        // It may have been a folder: of the files in one that is moved away, the system tells nothing.
        let gone: Vec<_> = (told.files.iter().filter(|file| !file.exists()))
            .map(|file| name_of(file))
            .collect();
        let was_in_gone_folder = |file: &Path| {
            !gone.is_empty()
                && (file.ancestors().skip(1)).any(|folder| gone.contains(&name_of(folder)))
        };
        let mut checks = Vec::new();
        let versions = (scan == Scan::Poll && !self.files.is_empty())
            .then(|| versions::read(self.files.values().map(|file| file.disk_path.as_path())));
        for (index, (content_path, file)) in self.files.iter_mut().enumerate() {
            let polled = versions
                .as_ref()
                .is_some_and(|v| file.version_changed(v[index]));
            let reads_content = scan == Scan::Full
                || polled
                || scan == Scan::Poll && told.any_file
                || file.could_not_be_read
                || !changed_names.is_empty() && changed_names.contains(&name_of(&file.disk_path));
            let may_be_replaced = (1..POLLS_UNTIL_REMOVED).contains(&file.missing_polls);
            let is_looked_at = told.any_file || was_in_gone_folder(&file.disk_path);
            if reads_content || is_looked_at || may_be_replaced {
                checks.push((content_path, file, reads_content));
            }
        }
        // map keeps content-path order even when the reads finish out of order.
        let mut changes = Vec::new();
        if !checks.is_empty() {
            let checked = blocking::map(checks, |(path, file, reads_content)| {
                file.look(path, reads_content)
            });
            changes.extend(checked.into_iter().flatten());
        }
        let told_folders: BTreeSet<_> = (told.files.iter())
            .flat_map(|file| [Some(file.as_path()), file.parent()])
            .flatten()
            .map(name_of)
            .collect();
        changes.extend(self.find_new_files(|folder| {
            scan != Scan::Notices || told.any_file || told_folders.contains(&name_of(folder))
        }));
        self.change_count += changes.len() as u64;
        changes
    }

    pub fn inspect(&self) -> Json {
        let files: Vec<_> = self
            .files
            .iter()
            .map(|(content_path, file)| {
                json_object! {
                    "logical_path": content_path.as_str(),
                    "physical_path": path_text(&file.disk_path),
                    "size_bytes": file.last_stamp.size_bytes,
                    "content_hash": file.last_hash,
                    "content_reads": file.content_reads,
                    "revision": file.revision,
                }
            })
            .collect();
        json_object! {
            "watched_count": self.files.len() as u64,
            "total_events_emitted": self.change_count,
            "files": Json::from(files),
        }
    }
}

impl WatchedFile {
    fn version_changed(&mut self, current: Option<versions::Version>) -> bool {
        let changed = current.is_none() || current != self.version;
        self.version = current;
        changed
    }

    fn change(&self, content_path: &str, content: Option<Vec<u8>>) -> FileChange {
        FileChange {
            content_path: content_path.to_owned(),
            disk_path: self.disk_path.clone(),
            revision: self.revision,
            content,
        }
    }

    fn look(&mut self, content_path: &str, reads_content: bool) -> Option<FileChange> {
        let Some(stamp) = FileStamp::read(&self.disk_path) else {
            self.version = None;
            self.missing_polls += 1;
            return (self.missing_polls == POLLS_UNTIL_REMOVED)
                .then(|| self.change(content_path, None));
        };
        let is_back = self.missing_polls >= POLLS_UNTIL_REMOVED;
        let is_only_truncated = stamp.size_bytes == 0 && self.last_stamp.size_bytes > 0;
        if is_only_truncated {
            self.version = None;
            return None;
        }
        if stamp == self.last_stamp && !reads_content && !is_back {
            self.missing_polls = 0;
            return None;
        }
        let content = read_file(&self.disk_path);
        self.could_not_be_read = content.is_err();
        let content = content.ok()?;
        self.content_reads += 1;
        self.last_stamp = stamp;
        self.missing_polls = 0;
        let hash = hash_of(&content);
        if hash == self.last_hash && !is_back {
            return None;
        }
        self.last_hash = hash;
        self.revision += 1;
        Some(self.change(content_path, Some(content)))
    }
}
