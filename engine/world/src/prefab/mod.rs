//! Prefabs: files of entities that a scene or a system places as a whole.

pub mod authoring;
mod instance;
mod reload;
mod template;
pub mod variant;

use std::collections::BTreeMap;
use std::rc::Rc;

pub use instance::{InstanceEntity, PendingSpawn, SpawnOptions, is_instance_root_component};
pub(crate) use instance::{erase_placement, take_scene_references};
pub use template::{PrefabEntity, PrefabTemplate};

use crate::world::World;
use crate::{Component, Reflect};
use plana_core::asset_path::{PREFAB_SUFFIX, PrefabPath};
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::reflect::FieldFilter;
use plana_platform::files::Files;

/// Root of a prefab instance: the prefab file it was spawned from
#[derive(Clone, Debug, Reflect, Component)]
#[component(fixed_at_spawn)]
pub struct Prefab {
    /// engine://prefabs/... or game://prefabs/....prefab.json
    pub path: PrefabPath,
}

/// The prefabs read so far, and where the others are read from.
#[derive(Clone, Default)]
pub struct PrefabLibrary {
    pub files: Option<Rc<dyn Files>>,
    templates: BTreeMap<String, Rc<PrefabTemplate>>,
    newly_read: Vec<String>,
}

impl PrefabLibrary {
    pub fn find(&self, path: &PrefabPath) -> Option<&Rc<PrefabTemplate>> {
        self.templates.get(path.as_str())
    }
    /// The next load of it reads the file again.
    pub fn forget(&mut self, path: &PrefabPath) {
        self.templates.remove(path.as_str());
    }
    pub fn clear(&mut self) {
        self.templates.clear();
        self.newly_read.clear();
    }
    /// Also true for the base of a variant read before.
    pub fn contains(&self, path: &str) -> bool {
        self.templates.contains_key(path)
            || self
                .templates
                .values()
                .any(|template| template.bases.iter().any(|base| base.as_str() == path))
    }
    pub fn content_hashes(&self) -> impl Iterator<Item = (&str, u64)> {
        self.templates
            .iter()
            .map(|(path, template)| (&**path, template.content_hash))
    }
    pub fn take_newly_read(&mut self) -> Vec<String> {
        std::mem::take(&mut self.newly_read)
    }
}

pub fn list_prefab_paths(files: &dyn Files) -> Vec<PrefabPath> {
    let folders = [
        "engine://prefabs",
        "engine://local/prefabs",
        "game://prefabs",
    ];
    folders
        .iter()
        .flat_map(|folder| files.list(folder, PREFAB_SUFFIX))
        .map(PrefabPath::from_text)
        .collect()
}

impl World {
    /// A component as the root of a prefab has it, for an entity that takes over the prefab's values.
    pub fn read_prefab_root<T: Component>(&mut self, path: &PrefabPath) -> Result<T> {
        let template = self.load_prefab(path)?;
        let Some(saved) = template.root().components.find(T::NAME) else {
            let message = format!("prefab '{}': its root has no {}", path.as_str(), T::NAME);
            return Err(Error::new(ErrorCode::NotFound, message));
        };
        let mut value = T::default();
        value.patch(saved, FieldFilter::Saved)?;
        Ok(value)
    }

    pub fn load_prefab(&mut self, path: &PrefabPath) -> Result<Rc<PrefabTemplate>> {
        if let Some(found) = self.prefabs.find(path) {
            return Ok(found.clone());
        }
        let Some(files) = &self.prefabs.files else {
            let message = format!(
                "prefab '{}': this world has no file system to read prefabs from",
                path.as_str()
            );
            return Err(Error::new(ErrorCode::Unsupported, message));
        };
        let template = Rc::new(PrefabTemplate::read_file(self, &**files, path)?);
        self.prefabs
            .templates
            .insert(path.as_str().to_owned(), template.clone());
        let read = std::iter::once(path)
            .chain(&template.bases)
            .map(|path| path.as_str().to_owned());
        self.prefabs.newly_read.extend(read);
        Ok(template)
    }
}
