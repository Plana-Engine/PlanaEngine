//! Where scenes, prefabs and tunings are read from, by content path (`engine://...`, `game://...`).

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::sync::Arc;

use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;

pub(crate) fn parse_json(path: &str, bytes: &[u8]) -> Result<Json> {
    Json::parse(bytes).context(format_args!("'{path}' is not valid JSON"))
}

pub trait Files {
    fn read(&self, path: &str) -> Result<Vec<u8>>;
    /// Each of the files. For many small ones this is far faster than one after the other.
    fn read_all(&self, paths: &[String]) -> Vec<Result<Vec<u8>>> {
        paths.iter().map(|path| self.read(path)).collect()
    }
    /// The first bytes of the file, at most this many.
    fn read_start(&self, path: &str, most_bytes: usize) -> Result<Vec<u8>> {
        let mut bytes = self.read(path)?;
        bytes.truncate(most_bytes);
        Ok(bytes)
    }
    fn write(&self, path: &str, text: &str) -> Result<()>;
    fn remove(&self, path: &str) -> Result<()> {
        Err(Error::refused(format!("'{path}' cannot be deleted here")))
    }
    /// The files under a folder and its subfolders that end in `suffix`, sorted.
    fn list(&self, folder: &str, suffix: &str) -> Vec<String>;

    fn exists(&self, path: &str) -> bool {
        self.read(path).is_ok()
    }
    fn read_json(&self, path: &str) -> Result<Json> {
        parse_json(path, &self.read(path)?)
    }
}

impl<T: Files + ?Sized> Files for Arc<T> {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        (**self).read(path)
    }
    fn read_all(&self, paths: &[String]) -> Vec<Result<Vec<u8>>> {
        (**self).read_all(paths)
    }
    fn read_start(&self, path: &str, most_bytes: usize) -> Result<Vec<u8>> {
        (**self).read_start(path, most_bytes)
    }
    fn write(&self, path: &str, text: &str) -> Result<()> {
        (**self).write(path, text)
    }
    fn remove(&self, path: &str) -> Result<()> {
        (**self).remove(path)
    }
    fn list(&self, folder: &str, suffix: &str) -> Vec<String> {
        (**self).list(folder, suffix)
    }
    fn exists(&self, path: &str) -> bool {
        (**self).exists(path)
    }
    fn read_json(&self, path: &str) -> Result<Json> {
        (**self).read_json(path)
    }
}

/// Files that are only in memory, for tests and tools.
#[derive(Default)]
pub struct MemoryFiles(RefCell<BTreeMap<String, Vec<u8>>>);

impl MemoryFiles {
    pub fn set(&self, path: &str, text: impl Into<Vec<u8>>) {
        self.0.borrow_mut().insert(path.to_owned(), text.into());
    }
}

impl Files for MemoryFiles {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        self.0
            .borrow()
            .get(path)
            .cloned()
            .ok_or_else(|| Error::not_found(format!("file not found: '{path}'")))
    }
    fn write(&self, path: &str, text: &str) -> Result<()> {
        self.set(path, text);
        Ok(())
    }
    fn remove(&self, path: &str) -> Result<()> {
        self.0.borrow_mut().remove(path);
        Ok(())
    }
    fn list(&self, folder: &str, suffix: &str) -> Vec<String> {
        let inside = |path: &&String| path.starts_with(folder) && path.ends_with(suffix);
        self.0.borrow().keys().filter(inside).cloned().collect()
    }
}
