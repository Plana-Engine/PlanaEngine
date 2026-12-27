//! Finds the names of assets in text and follows what the named files name in turn.

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};

use memchr::memmem;

use crate::files::{cooked_path_of, load_manifest, manifest_path_in};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_platform::disk::read_file;

pub struct AssetName<'a> {
    pub name: String,
    /// The text in front of the name.
    pub before: &'a [u8],
}

fn is_name_character(letter: u8) -> bool {
    letter.is_ascii_alphanumeric() || b"_-./".contains(&letter)
}

/// The names in the text that begin with the root ("engine://" or "game://").
pub fn find_asset_names<'a>(text: &'a [u8], root: &str) -> Vec<AssetName<'a>> {
    memmem::find_iter(text, root)
        .map(|start| {
            let rest = &text[start + root.len()..];
            let tail = rest.iter().take_while(|&&letter| is_name_character(letter));
            let name = root
                .chars()
                .chain(tail.map(|&letter| char::from(letter)))
                .collect();
            AssetName {
                name,
                before: &text[..start],
            }
        })
        .collect()
}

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
        self.manifest.get("Assets")
    }
    pub fn models(&self) -> &Json {
        self.manifest.get("Models")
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
        if let Some(asset) = self.content.assets().find(name) {
            let cooked_path = cooked_path_of(asset);
            self.cooked_paths.insert(cooked_path.to_owned());
            self.add_skeleton_and_avatar(name);
            // A cooked mesh names its materials and a material its textures, in the metadata of the cooked file.
            return self.add_names_in_file(&self.content.cooked_file(cooked_path));
        }
        if let Some(model) = self.content.models().find(name) {
            self.add_names(model.to_compact_text().as_bytes());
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
