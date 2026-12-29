//! Finds the names of assets in text and follows what the named files name in turn.

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};

use crate::files::{cooked_path_of, load_manifest, manifest_path_in};
use plana_asset::fracture::fracture_key;
use plana_asset::named_assets::find_asset_names;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::scene_files::{ENTITY_SUFFIX, entity_folder_of};
use plana_platform::disk::read_file;

pub struct ContentFolder {
    /// What the names of its files begin with.
    pub root: &'static str,
    pub folder: PathBuf,
    cooked: PathBuf,
    manifest: Json,
}

impl ContentFolder {
    /// `cooked` is the folder that this content was cooked into.
    pub fn open(root: &'static str, folder: &Path, cooked: &Path) -> Result<Self> {
        let manifest = load_manifest(&manifest_path_in(cooked))?;
        Ok(Self {
            root,
            folder: folder.to_owned(),
            cooked: cooked.to_owned(),
            manifest,
        })
    }
    pub fn assets(&self) -> &Json {
        &self.manifest["assets"]
    }
    pub fn models(&self) -> &Json {
        &self.manifest["models"]
    }
    pub fn file_of(&self, name: &str) -> PathBuf {
        self.folder
            .join(name.strip_prefix(self.root).unwrap_or(name))
    }
    /// The file of an asset that the manifest lists as "cooked/<file>".
    pub fn cooked_file(&self, cooked_path: &str) -> PathBuf {
        let name = cooked_path.strip_prefix("cooked/").unwrap_or(cooked_path);
        self.cooked.join(name)
    }
    /// The names of the files that hold the entities of a scene; none for any other file.
    pub fn entity_files_of(&self, name: &str) -> Vec<String> {
        let Some(folder) = entity_folder_of(name) else {
            return Vec::new();
        };
        let entries = self.file_of(&folder).read_dir();
        let entries = entries.into_iter().flatten().flatten();
        let names = entries.map(|entry| entry.file_name().to_string_lossy().into_owned());
        names
            .filter(|name| name.ends_with(ENTITY_SUFFIX))
            .map(|name| format!("{folder}{name}"))
            .collect()
    }
    pub fn has_file(&self, name: &str) -> bool {
        self.file_of(name).is_file()
    }
}

/// Collects names of one content folder, what those name in turn, and the cooked files of the assets among them.
pub struct AssetFollower<'a> {
    content: &'a ContentFolder,
    names: BTreeSet<String>,
    waiting: Vec<String>,
    cooked_paths: BTreeSet<String>,
}

impl<'a> AssetFollower<'a> {
    pub fn new(content: &'a ContentFolder) -> Self {
        Self {
            content,
            names: BTreeSet::new(),
            waiting: Vec::new(),
            cooked_paths: BTreeSet::new(),
        }
    }
    pub fn names(&self) -> &BTreeSet<String> {
        &self.names
    }
    pub fn into_parts(self) -> (BTreeSet<String>, BTreeSet<String>) {
        (self.names, self.cooked_paths)
    }

    pub fn add_names(&mut self, text: &[u8]) {
        for found in find_asset_names(text, self.content.root) {
            self.add(found.name);
        }
    }
    pub fn add(&mut self, name: String) {
        if self.names.insert(name.clone()) {
            self.waiting.push(name);
        }
    }
    pub fn add_assets_under(&mut self, start: &str) {
        for key in self
            .content
            .assets()
            .members()
            .keys()
            .filter(|key| key.starts_with(start))
        {
            self.add(key.clone());
        }
    }

    pub fn follow(&mut self) -> Result<()> {
        while let Some(name) = self.waiting.pop() {
            self.follow_name(&name)?;
        }
        Ok(())
    }

    fn follow_name(&mut self, name: &str) -> Result<()> {
        let fracture = fracture_key(name);
        if self.content.assets().contains(&fracture) {
            self.add(fracture);
        }
        if let Some(asset) = self.content.assets().get(name) {
            let cooked_path = cooked_path_of(asset);
            self.cooked_paths.insert(cooked_path.to_owned());
            self.add_skeleton_and_avatar(name);
            // A cooked mesh names its materials and a material its textures, in the metadata of the cooked file.
            return self.add_names_in_file(&self.content.cooked_file(cooked_path));
        }
        if let Some(model) = self.content.models().get(name) {
            self.add_names(model.to_compact_text().as_bytes());
        }
        for file in self.content.entity_files_of(name) {
            self.add(file);
        }
        if name.ends_with(".json") && self.content.has_file(name) {
            return self.add_names_in_file(&self.content.file_of(name));
        }
        Ok(())
    }

    fn add_names_in_file(&mut self, file: &Path) -> Result<()> {
        self.add_names(&read_file(file)?);
        Ok(())
    }

    /// The engine finds a character's skeleton and avatar by the name of its mesh or of each other.
    fn add_skeleton_and_avatar(&mut self, key: &str) {
        let model = key.rsplit_once('/').map_or(key, |(model, _)| model);
        if self.content.models().contains(model) && !key.contains("/anim_") {
            self.add_assets_under(&format!("{model}/skeleton"));
            self.add_assets_under(&format!("{model}/avatar"));
        }
    }
}
