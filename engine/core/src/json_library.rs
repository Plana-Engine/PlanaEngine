//! Parsed JSON files by content path, each read once.

use std::collections::BTreeMap;
use std::sync::Arc;

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;

use crate::files::Files;

/// What a kind of JSON file holds.
pub trait JsonDocument: Sized {
    /// As messages name it: `Sound cue`.
    const NAME: &str;
    fn parse(root: &Json, path: &str) -> Result<Self>;
    /// Adds what tools show of it.
    fn inspect(&self, _out: &mut Json) {}
}

struct Entry<T> {
    loaded: Option<Arc<T>>,
    error: Option<String>,
    is_missing: bool,
}

pub struct JsonLibrary<T> {
    entries: BTreeMap<String, Entry<T>>,
    newly_read: Vec<String>,
}

impl<T> Default for JsonLibrary<T> {
    fn default() -> Self {
        Self {
            entries: BTreeMap::new(),
            newly_read: Vec::new(),
        }
    }
}

impl<T: JsonDocument> JsonLibrary<T> {
    pub fn find(&self, path: &str) -> Option<Arc<T>> {
        self.entries.get(path)?.loaded.clone()
    }
    pub fn contains(&self, path: &str) -> bool {
        self.entries.contains_key(path)
    }

    /// Reads and parses the file the first time a path is asked for.
    pub fn get_or_load(&mut self, path: &str, files: &dyn Files) -> Option<Arc<T>> {
        if !self.entries.contains_key(path) {
            self.read(path, files);
        }
        self.find(path)
    }

    /// Takes new content for a path; when it is invalid the old document stays.
    pub fn set_json(&mut self, path: &str, root: &Json) -> Result<()> {
        match T::parse(root, path) {
            Ok(document) => {
                self.entries.insert(path.to_owned(), Entry::of(document));
                Ok(())
            }
            Err(error) => {
                if let Some(entry) = self.entries.get_mut(path) {
                    entry.error = Some(error.message.clone());
                }
                Err(error)
            }
        }
    }

    /// Reads the files that did not exist when they were asked for and exist now.
    pub fn read_appeared_files(&mut self, files: &dyn Files) {
        let missing = self.entries.iter().filter(|(_, entry)| entry.is_missing);
        let appeared = missing.filter(|(path, _)| files.exists(path));
        let appeared: Vec<_> = appeared.map(|(path, _)| path.clone()).collect();
        for path in appeared {
            self.read(&path, files);
        }
    }

    pub fn take_newly_read_paths(&mut self) -> Vec<String> {
        std::mem::take(&mut self.newly_read)
    }
    pub fn clear(&mut self) {
        *self = Self::default();
    }

    fn read(&mut self, path: &str, files: &dyn Files) {
        let read = if path.is_empty() {
            let message = "a component names no file, so it does nothing";
            Err(Error::new(ErrorCode::NotFound, message))
        } else {
            files.read_json(path)
        };
        let is_missing = matches!(&read, Err(error) if error.code == ErrorCode::NotFound);
        if !is_missing {
            self.newly_read.push(path.to_owned());
        }
        let parsed = match read {
            Ok(root) => T::parse(&root, path).inspect_err(|error| {
                log::warn!("{} '{path}' is invalid: {}", T::NAME, error.message);
            }),
            Err(error) => {
                log::warn!("{}: {}", T::NAME, error.message);
                Err(error)
            }
        };
        let entry = parsed.map_or_else(
            |error| Entry {
                loaded: None,
                error: Some(error.message),
                is_missing,
            },
            Entry::of,
        );
        self.entries.insert(path.to_owned(), entry);
    }

    pub fn inspect(&self) -> Json {
        let entries: Vec<_> = self
            .entries
            .iter()
            .map(|(path, entry)| {
                let mut shown =
                    json_object! { "Path": path.as_str(), "Loaded": entry.loaded.is_some() };
                if let Some(error) = &entry.error {
                    shown.set("Error", error);
                }
                if let Some(document) = &entry.loaded {
                    document.inspect(&mut shown);
                }
                shown
            })
            .collect();
        entries.into()
    }
}

impl<T> Entry<T> {
    fn of(document: T) -> Self {
        Self {
            loaded: Some(Arc::new(document)),
            error: None,
            is_missing: false,
        }
    }
}
