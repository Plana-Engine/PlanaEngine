//! What the picture of a file shows: the file, and all that it names.

use std::collections::{BTreeMap, BTreeSet, HashMap};
use std::fmt::Write as _;

use plana_asset::asset_manager::AssetManager;
use plana_core::hash::{hash_bytes64, hash_string64};
use plana_core::json::Json;
use plana_core::scene_files::list_files_of;
use plana_platform::disk::FileStamp;
use plana_platform::file_system::FileSystem;

use crate::content_kind::find_content_kind;

struct ReadFile {
    /// `None` in a package, whose files do not change.
    stamp: Option<FileStamp>,
    text_hash: u64,
    /// The files that it names. `None` when it is no JSON.
    names: Option<Vec<String>>,
}

/// Remembers what it read, so that another look at the same files only asks whether they changed.
#[derive(Default)]
pub struct SeenContent {
    read: HashMap<String, ReadFile>,
    /// The cooked file of every asset, whose name says what it holds.
    cooked: BTreeMap<String, String>,
    manifest_revision: Option<u64>,
}

fn add_named_files(value: &Json, names: &mut Vec<String>) {
    if let Some(text) = value.as_str() {
        if text.contains("://") && find_content_kind(text).is_some() {
            names.push(text.to_owned());
        }
        return;
    }
    for element in value.elements() {
        add_named_files(element, names);
    }
    for member in value.members().values() {
        add_named_files(member, names);
    }
}

fn read(files: &FileSystem, path: &str, stamp: Option<FileStamp>) -> Option<ReadFile> {
    let bytes = files.read_bytes(path).ok()?;
    let names = Json::parse(&bytes).ok().map(|file| {
        let mut names = Vec::new();
        add_named_files(&file, &mut names);
        names
    });
    Some(ReadFile {
        stamp,
        text_hash: hash_bytes64(&bytes),
        names,
    })
}

impl SeenContent {
    /// Before a look at some files. A changed model counts once it is cooked, since the engine draws the cooked one.
    pub fn follow_cooked_assets(&mut self, assets: &AssetManager) {
        let revision = Some(assets.manifest_revision());
        if self.manifest_revision != revision {
            self.manifest_revision = revision;
            self.cooked = assets.list_cooked();
        }
    }

    /// Another number once the picture of the prefab, effect or scene may look different. `None` when the file cannot
    /// be read.
    pub fn hash(&mut self, files: &FileSystem, path: &str) -> Option<u64> {
        let mut seen = String::new();
        let mut added = BTreeSet::from([path.to_owned()]);
        let mut waiting = vec![path.to_owned()];
        while let Some(next) = waiting.pop() {
            if !next.ends_with(".json") {
                self.add_cooked(&next, &mut seen);
                continue;
            }
            for file in list_files_of(files, &next).into_iter().skip(1) {
                if added.insert(file.clone()) {
                    waiting.push(file);
                }
            }
            let file = self.read_again(files, &next);
            let names = file.and_then(|file| {
                _ = write!(seen, "{:016x} ", file.text_hash);
                file.names.as_ref()
            });
            if names.is_none() && next == path {
                return None;
            }
            for name in names.into_iter().flatten() {
                if added.insert(name.clone()) {
                    waiting.push(name.clone());
                }
            }
        }
        Some(hash_string64(&seen))
    }

    fn read_again(&mut self, files: &FileSystem, path: &str) -> Option<&ReadFile> {
        let file = files.find_mounted_loose_file(path);
        let stamp = file.and_then(|file| FileStamp::read(&file));
        let is_known = |read: &ReadFile| read.stamp == stamp;
        if !self.read.get(path).is_some_and(is_known) {
            match read(files, path, stamp) {
                Some(read) => self.read.insert(path.to_owned(), read),
                None => self.read.remove(path),
            };
        }
        self.read.get(path)
    }

    /// The parts of a model are assets under its name.
    fn add_cooked(&self, path: &str, seen: &mut String) {
        let parts = self.cooked.range(path.to_owned()..);
        for (key, cooked) in parts.take_while(|(key, _)| key.starts_with(path)) {
            _ = write!(seen, "{key}={cooked} ");
        }
    }
}
