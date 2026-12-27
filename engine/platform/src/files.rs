//! Where scenes, prefabs and tunings are read from, by content path (`engine://...`, `game://...`).

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::path::PathBuf;

use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;

pub trait Files {
    fn read(&self, path: &str) -> Result<Vec<u8>>;
    fn write(&self, path: &str, text: &str) -> Result<()>;
    /// The files under a folder and its subfolders that end in `suffix`, sorted.
    fn list(&self, folder: &str, suffix: &str) -> Vec<String>;

    fn read_json(&self, path: &str) -> Result<Json> {
        Json::parse(&self.read(path)?).context(format!("'{path}' is not valid JSON"))
    }
}

fn not_found(path: &str) -> Error {
    Error::new(ErrorCode::NotFound, format!("file not found: '{path}'"))
}

/// Each content root (`engine://`, `game://`) in a folder on disk.
#[derive(Default)]
pub struct ContentFolders {
    roots: Vec<(&'static str, PathBuf)>,
}

impl ContentFolders {
    #[must_use]
    pub fn with(mut self, root: &'static str, folder: impl Into<PathBuf>) -> Self {
        self.roots.push((root, folder.into()));
        self
    }
    fn find(&self, path: &str) -> Option<PathBuf> {
        let is_inside = |rest: &str| !rest.split(['/', '\\']).any(|part| part == "..");
        self.roots.iter().find_map(|(root, folder)| {
            Some(folder.join(path.strip_prefix(root).filter(|rest| is_inside(rest))?))
        })
    }
}

impl Files for ContentFolders {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        let place = self.find(path).ok_or_else(|| not_found(path))?;
        std::fs::read(place).map_err(|error| match error.kind() {
            std::io::ErrorKind::NotFound => not_found(path),
            _ => Error::new(ErrorCode::IoFailed, format!("'{path}': {error}")),
        })
    }
    fn write(&self, path: &str, text: &str) -> Result<()> {
        let place = self.find(path).ok_or_else(|| not_found(path))?;
        let folder = place.parent().map_or(Ok(()), std::fs::create_dir_all);
        folder
            .and_then(|()| std::fs::write(place, text))
            .map_err(|error| Error::new(ErrorCode::IoFailed, format!("'{path}': {error}")))
    }
    fn list(&self, folder: &str, suffix: &str) -> Vec<String> {
        let mut found = Vec::new();
        let mut waiting = vec![folder.trim_end_matches('/').to_owned()];
        while let Some(folder) = waiting.pop() {
            let Some(entries) = self
                .find(&folder)
                .and_then(|place| std::fs::read_dir(place).ok())
            else {
                continue;
            };
            for entry in entries.flatten() {
                let Ok(name) = entry.file_name().into_string() else {
                    continue;
                };
                let path = format!("{folder}/{name}");
                if entry.path().is_dir() {
                    waiting.push(path);
                } else if name.ends_with(suffix) {
                    found.push(path);
                }
            }
        }
        found.sort();
        found
    }
}

/// Files that are only in memory, for tests and tools.
#[derive(Default)]
pub struct MemoryFiles(RefCell<BTreeMap<String, Vec<u8>>>);

impl MemoryFiles {
    pub fn set(&self, path: &str, text: impl Into<Vec<u8>>) {
        self.0.borrow_mut().insert(path.to_owned(), text.into());
    }
    pub fn remove(&self, path: &str) {
        self.0.borrow_mut().remove(path);
    }
}

impl Files for MemoryFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        self.0
            .borrow()
            .get(path)
            .cloned()
            .ok_or_else(|| not_found(path))
    }
    fn write(&self, path: &str, text: &str) -> Result<()> {
        self.set(path, text);
        Ok(())
    }
    fn list(&self, folder: &str, suffix: &str) -> Vec<String> {
        let inside = |path: &&String| path.starts_with(folder) && path.ends_with(suffix);
        self.0.borrow().keys().filter(inside).cloned().collect()
    }
}
