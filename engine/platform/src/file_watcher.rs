//! Tells when the content of single files changed.

use std::collections::BTreeSet;
use std::hash::{DefaultHasher, Hash as _, Hasher as _};
use std::path::{Path, PathBuf};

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
    content_path: String,
    disk_path: PathBuf,
    last_stamp: FileStamp,
    last_hash: u64,
    revision: u64,
    could_not_be_read: bool,
    missing_polls: u32,
}

/// Many programs save by replacing the file, so for a moment there is none.
const POLLS_UNTIL_REMOVED: u32 = 3;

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

#[derive(Default)]
pub struct FileWatcher {
    folders: FolderWatcher,
    files: Vec<WatchedFile>,
    change_count: u64,
}

impl FileWatcher {
    /// One watch for all files below, instead of one for the folder of each file.
    pub fn watch_folder(&mut self, folder: &Path) {
        self.folders.watch(folder);
    }

    pub fn watch_file(&mut self, content_path: &str, disk_path: &Path) -> Result<()> {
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
        let last_hash = hash_of(&read_file(disk_path)?);
        let known = self
            .files
            .iter()
            .position(|file| file.content_path == content_path);
        let revision = known.map_or(0, |index| self.files.remove(index).revision);
        self.files.push(WatchedFile {
            content_path: content_path.to_owned(),
            disk_path: disk_path.to_owned(),
            last_stamp,
            last_hash,
            revision,
            could_not_be_read: false,
            missing_polls: 0,
        });
        Ok(())
    }

    pub fn is_watching(&self, content_path: &str) -> bool {
        self.files
            .iter()
            .any(|file| file.content_path == content_path)
    }
    pub fn unwatch_file(&mut self, content_path: &str) {
        self.files.retain(|file| file.content_path != content_path);
    }
    pub fn watched_count(&self) -> usize {
        self.files.len()
    }

    pub fn take_changes(&mut self) -> Vec<FileChange> {
        self.look_for_changes(false)
    }
    /// Reads every file, also those of which the system told nothing.
    pub fn read_all_for_changes(&mut self) -> Vec<FileChange> {
        self.look_for_changes(true)
    }

    fn look_for_changes(&mut self, read_all: bool) -> Vec<FileChange> {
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
        let mut changes = Vec::new();
        for file in &mut self.files {
            let reads_content = read_all
                || file.could_not_be_read
                || !changed_names.is_empty() && changed_names.contains(&name_of(&file.disk_path));
            let may_be_replaced = (1..POLLS_UNTIL_REMOVED).contains(&file.missing_polls);
            let is_looked_at = told.any_file || was_in_gone_folder(&file.disk_path);
            if reads_content || is_looked_at || may_be_replaced {
                changes.extend(file.look(reads_content));
            }
        }
        self.change_count += changes.len() as u64;
        changes
    }

    pub fn inspect(&self) -> Json {
        let files: Vec<_> = self
            .files
            .iter()
            .map(|file| {
                json_object! {
                    "logical_path": file.content_path.as_str(),
                    "physical_path": path_text(&file.disk_path),
                    "size_bytes": file.last_stamp.size_bytes,
                    "content_hash": file.last_hash,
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
    fn change(&self, content: Option<Vec<u8>>) -> FileChange {
        FileChange {
            content_path: self.content_path.clone(),
            disk_path: self.disk_path.clone(),
            revision: self.revision,
            content,
        }
    }

    fn look(&mut self, reads_content: bool) -> Option<FileChange> {
        let Some(stamp) = FileStamp::read(&self.disk_path) else {
            self.missing_polls += 1;
            return (self.missing_polls == POLLS_UNTIL_REMOVED).then(|| self.change(None));
        };
        let is_back = self.missing_polls >= POLLS_UNTIL_REMOVED;
        let is_only_truncated = stamp.size_bytes == 0 && self.last_stamp.size_bytes > 0;
        if is_only_truncated {
            return None;
        }
        if stamp == self.last_stamp && !reads_content && !is_back {
            self.missing_polls = 0;
            return None;
        }
        let content = read_file(&self.disk_path);
        self.could_not_be_read = content.is_err();
        let content = content.ok()?;
        self.last_stamp = stamp;
        self.missing_polls = 0;
        let hash = hash_of(&content);
        if hash == self.last_hash && !is_back {
            return None;
        }
        self.last_hash = hash;
        self.revision += 1;
        Some(self.change(Some(content)))
    }
}
