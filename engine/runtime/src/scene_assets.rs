//! What the entities of a scene name, and all that is loaded for it.

use std::cell::RefCell;
use std::collections::{BTreeSet, HashMap};
use std::rc::Rc;
use std::sync::Arc;

use plana_asset::animation::AnimationClip;
use plana_asset::asset_manager::{AssetManager, LoadedAsset};
use plana_asset::cloth_folds::ClothFolds;
use plana_asset::format::AssetKind;
use plana_asset::fracture::{Fracture, fracture_key};
use plana_asset::lease::{Lease, LoadState};
use plana_asset::manifest::CookedModel;
use plana_asset::material::Material;
use plana_asset::mesh::Mesh;
use plana_asset::skeleton::Skeleton;
use plana_asset::texture::Texture;
use plana_core::asset_path::SCENE_SUFFIX;
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::reflect::FieldFilter;
use plana_core::string_id::StringId;
use plana_platform::file_system::FileSystem;
use plana_world::entity::EntityId;
use plana_world::world::World;
use rustc_hash::FxHashSet;

use crate::runtime::particle_edits::EFFECT_SUFFIX;

pub(crate) fn collect_paths(value: &Json, paths: &mut BTreeSet<String>) {
    if let Some(text) = value.as_str()
        && (text.starts_with("engine://") || text.starts_with("game://"))
    {
        paths.insert(text.to_owned());
    }
    for element in value.elements() {
        collect_paths(element, paths);
    }
    for member in value.members().values() {
        collect_paths(member, paths);
    }
}

/// The content files that stand in the components, in order.
pub fn list_named_files(world: &World) -> Vec<String> {
    list_files_named_by(world, world.entities().all())
}

fn list_files_named_by(world: &World, entities: impl IntoIterator<Item = EntityId>) -> Vec<String> {
    let mut paths = BTreeSet::new();
    for entity in entities {
        collect_paths(
            &world.entity_to_json(entity, FieldFilter::Saved),
            &mut paths,
        );
    }
    paths.into_iter().collect()
}

trait SceneAsset {
    fn is_loading(&self) -> bool;
    /// The assets that this one needs, once it is loaded.
    fn named_assets(&self) -> Vec<String>;
}

struct Named<T: LoadedAsset> {
    lease: Lease<T>,
    names: fn(&T) -> Vec<String>,
}

impl<T: LoadedAsset> SceneAsset for Named<T> {
    fn is_loading(&self) -> bool {
        self.lease.state() == LoadState::Loading
    }
    fn named_assets(&self) -> Vec<String> {
        self.lease
            .get()
            .map_or_else(Vec::new, |asset| (self.names)(asset))
    }
}

/// Another scene is loaded only when the game goes there, and the UI has its own copies of its images.
fn names_assets_of_this_scene(path: &str) -> bool {
    path.ends_with(".json") && !path.ends_with(SCENE_SUFFIX) && !path.ends_with(".ui.json")
}

/// Loads in the background what a scene names, and what that names in turn. Keeps it loaded until it is cleared.
pub(crate) struct SceneAssets {
    files: Arc<FileSystem>,
    assets: Arc<AssetManager>,
    seen: BTreeSet<String>,
    /// What the JSON files of the scene name, as many of its parts name the same ones.
    named_in_files: Rc<RefCell<HashMap<String, Rc<BTreeSet<String>>>>>,
    surface_code: BTreeSet<Arc<str>>,
    effect_textures: BTreeSet<StringId>,
    effect_meshes: BTreeSet<StringId>,
    loading: Vec<Box<dyn SceneAsset>>,
    loaded: Vec<Box<dyn SceneAsset>>,
}

impl SceneAssets {
    pub fn new(files: Arc<FileSystem>, assets: Arc<AssetManager>) -> Self {
        Self {
            files,
            assets,
            seen: BTreeSet::new(),
            named_in_files: Rc::default(),
            surface_code: BTreeSet::new(),
            effect_textures: BTreeSet::new(),
            effect_meshes: BTreeSet::new(),
            loading: Vec::new(),
            loaded: Vec::new(),
        }
    }

    /// For other files of the same scene.
    pub fn new_beside(&self) -> Self {
        Self {
            named_in_files: self.named_in_files.clone(),
            ..Self::new(self.files.clone(), self.assets.clone())
        }
    }

    pub fn clear(&mut self) {
        self.named_in_files = Rc::default();
        self.seen.clear();
        self.surface_code.clear();
        self.effect_textures.clear();
        self.effect_meshes.clear();
        self.loading.clear();
        self.loaded.clear();
    }

    pub fn count(&self) -> usize {
        self.loading.len() + self.loaded.len()
    }
    pub fn loaded_count(&self) -> usize {
        self.loaded.len()
    }

    /// The content paths of the surface shaders of everything loaded, also of what is not in the world yet.
    pub fn surface_code(&self) -> impl Iterator<Item = &Arc<str>> {
        self.surface_code.iter()
    }

    /// Of every particle effect that may start, also of those that nothing plays yet.
    pub fn effect_textures(&self) -> impl Iterator<Item = StringId> {
        self.effect_textures.iter().copied()
    }
    pub fn effect_meshes(&self) -> impl Iterator<Item = StringId> {
        self.effect_meshes.iter().copied()
    }

    pub fn add_world(&mut self, world: &World, but_not: &FxHashSet<EntityId>) {
        let entities = world.entities().all().into_iter();
        let entities = entities.filter(|entity| !but_not.contains(entity));
        self.add_files(&list_files_named_by(world, entities));
    }

    pub fn add_files<'a>(&mut self, paths: impl IntoIterator<Item = &'a String>) {
        for path in paths {
            self.add(path);
        }
    }

    fn load<T: LoadedAsset>(&mut self, path: &str, names: fn(&T) -> Vec<String>) {
        let lease = self.assets.load(path);
        self.loading.push(Box::new(Named { lease, names }));
    }

    fn add(&mut self, path: &str) {
        if !self.seen.insert(path.to_owned()) {
            return;
        }
        let fracture = fracture_key(path);
        if self.assets.cooked_kind(&fracture).is_some() {
            self.add(&fracture);
        }
        match self.assets.cooked_kind(path) {
            Some(AssetKind::Mesh) => {
                return self.load::<Mesh>(path, |mesh| mesh.material_paths.clone());
            }
            Some(AssetKind::Material) => {
                return self.load::<Material>(path, |material| {
                    let textures = material.textures.iter();
                    let textures = textures.map(|(_, path)| path.to_owned());
                    let layers = material.layer_materials.iter();
                    textures
                        .chain(layers.filter(|path| !path.is_empty()).cloned())
                        .chain(material.custom_shader.clone())
                        .chain(material.cloth_folds.clone())
                        .collect()
                });
            }
            Some(AssetKind::Texture) => return self.load::<Texture>(path, |_| Vec::new()),
            Some(AssetKind::Skeleton) => return self.load::<Skeleton>(path, |_| Vec::new()),
            Some(AssetKind::Animation) => return self.load::<AnimationClip>(path, |_| Vec::new()),
            Some(AssetKind::ClothFolds) => {
                return self.load::<ClothFolds>(path, |_| Vec::new());
            }
            Some(AssetKind::Fracture) => {
                return self.load::<Fracture>(path, |fracture| {
                    let dust = fracture.dust.as_str().to_owned();
                    fracture
                        .mesh_paths()
                        .iter()
                        .cloned()
                        .chain([dust])
                        .collect()
                });
            }
            _ => {}
        }
        if path.ends_with(".slang") {
            self.surface_code.insert(path.into());
        } else if let Some(model) = self.assets.cooked_model(path) {
            self.add_model(&model);
        } else if names_assets_of_this_scene(path) {
            let names = self.read_names_in(path);
            if path.ends_with(EFFECT_SUFFIX) {
                self.note_effect(&names);
            }
            self.add_files(&*names);
        }
    }

    fn note_effect(&mut self, names: &BTreeSet<String>) {
        for name in names {
            match self.assets.cooked_kind(name) {
                Some(AssetKind::Texture) => self.effect_textures.insert(StringId::new(name)),
                Some(AssetKind::Mesh) => self.effect_meshes.insert(StringId::new(name)),
                _ => false,
            };
        }
    }

    fn read_names_in(&self, path: &str) -> Rc<BTreeSet<String>> {
        let mut known = self.named_in_files.borrow_mut();
        let names = known.entry(path.to_owned()).or_insert_with(|| {
            let mut names = BTreeSet::new();
            // Whoever uses the file reports what is wrong with it.
            if let Ok(root) = self.files.read_json(path) {
                collect_paths(&root, &mut names);
            }
            Rc::new(names)
        });
        names.clone()
    }

    /// The animations of the model are left to who plays them by name: a character library has hundreds.
    fn add_model(&mut self, model: &CookedModel) {
        let nodes = model.nodes.iter().flat_map(|node| {
            let parts = node.mesh_path.iter().chain(&node.skeleton_path);
            parts.chain(&node.material_paths)
        });
        for path in model.skeleton_path.iter().chain(nodes) {
            self.add(path);
        }
    }

    /// Whether everything is loaded, or failed to.
    pub fn update(&mut self) -> bool {
        loop {
            let (loading, done): (Vec<_>, Vec<_>) = std::mem::take(&mut self.loading)
                .into_iter()
                .partition(|asset| asset.is_loading());
            self.loading = loading;
            if done.is_empty() {
                return self.loading.is_empty();
            }
            for asset in done {
                for path in asset.named_assets() {
                    self.add(&path);
                }
                self.loaded.push(asset);
            }
        }
    }
}
