//! Loads cooked assets in the background and swaps those whose cooked file changed.

use std::collections::{BTreeMap, BTreeSet, HashMap, HashSet};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex, PoisonError, RwLock, RwLockReadGuard, RwLockWriteGuard};

use plana_core::blocking;
use plana_core::error::{ErrorCode, Result};
use plana_core::hash::hash_string64;
use plana_core::json::Json;
use plana_core::json_object;

use crate::animation::AnimationClip;
use crate::cloth_folds::ClothFolds;
use crate::format::{AssetKind, Container, MeshEmission, MeshHeader, chunk};
use crate::fracture::Fracture;
use crate::humanoid::Avatar;
use crate::lease::{Asset, Lease, LoadCounts, MovedAsset, SharedFiles, Table};
use crate::manifest::{CookedAsset, CookedModel, Manifest, check_asset_key};
use crate::material::Material;
use crate::mesh::Mesh;
use crate::skeleton::Skeleton;
use crate::texture::Texture;

struct KnownAvatar {
    avatar: Arc<Avatar>,
    is_made: bool,
    /// Its bones name joints of a skeleton that was not loaded.
    awaits_skeleton: bool,
}

/// What a manifest named when it was last read: what it names no longer goes away with the next read.
#[derive(Default)]
struct ManifestKeys {
    assets: Vec<String>,
    models: Vec<String>,
}

#[derive(Default)]
struct State {
    cooked_assets: HashMap<String, CookedAsset>,
    models: HashMap<String, Arc<CookedModel>>,
    keys_by_manifest: HashMap<String, ManifestKeys>,
    avatars: HashMap<String, KnownAvatar>,
    tables: Tables,
}

/// A kind that has a table in the asset manager.
pub trait LoadedAsset: Asset {
    #[doc(hidden)]
    fn table(tables: &Tables) -> &Table<Self>;
    #[doc(hidden)]
    fn table_mut(tables: &mut Tables) -> &mut Table<Self>;
}

macro_rules! loaded_assets {
    ($($field:ident: $kind:ty = $name:literal, $count:literal;)*) => {
        #[doc(hidden)]
        #[derive(Default)]
        pub struct Tables { $($field: Table<$kind>,)* }

        $(impl Asset for $kind {
            const NAME: &'static str = $name;
            fn read(logical_path: &str, bytes: &[u8]) -> Result<Self> { Self::read(logical_path, bytes) }
            fn set_logical_path(&mut self, path: String) { self.logical_path = path; }
        }
        impl LoadedAsset for $kind {
            fn table(tables: &Tables) -> &Table<Self> { &tables.$field }
            fn table_mut(tables: &mut Tables) -> &mut Table<Self> { &mut tables.$field }
        })*

        /// Keys whose assets were in use when their file changed.
        struct MovedInUse { $($field: Vec<String>,)* }

        impl Tables {
            fn unload_moved(&mut self, moved: &[MovedAsset]) -> MovedInUse {
                MovedInUse { $($field: self.$field.unload_moved(moved),)* }
            }
            fn unload_failed(&mut self) { $(self.$field.unload_failed();)* }
            fn unload_unused(&mut self) -> usize { 0 $(+ self.$field.unload_unused())* }
            fn count_loading(&self) -> usize { 0 $(+ self.$field.count_loading())* }
            fn add_counts(&self, report: &mut Json) { $(report.set($count, self.$field.count());)* }
        }

        impl AssetManager {
            /// Every part of a changed model is ready before the next frame asks for it, so that a frame never mixes
            /// old and new parts.
            fn load_all_now(&self, keys: &MovedInUse) {
                $(let $field: Vec<Lease<$kind>> = keys.$field.iter().map(|key| self.load(key)).collect();)*
                $($field.iter().for_each(Lease::wait);)*
            }
        }
    };
}

loaded_assets! {
    meshes: Mesh = "mesh", "alive_meshes";
    textures: Texture = "texture", "alive_textures";
    materials: Material = "material", "alive_materials";
    skeletons: Skeleton = "skeleton", "alive_skeletons";
    animations: AnimationClip = "animation", "alive_animations";
    cloth_folds: ClothFolds = "cloth folds", "alive_cloth_folds";
    fractures: Fracture = "fracture", "alive_fractures";
}

impl State {
    fn cooked_path_of<'a>(&'a self, key: &'a str) -> &'a str {
        self.cooked_assets.get(key).map_or(key, |asset| &asset.path)
    }

    fn find_ready_skeleton(&self, key: &str) -> Option<Arc<Skeleton>> {
        let skeletons = &self.tables.skeletons;
        let ready = skeletons.find_ready(key);
        ready.or_else(|| skeletons.find_ready(self.cooked_path_of(key)))
    }

    /// The files that may hold the avatar, and the key of its skeleton. The key names the avatar itself, or a skeleton
    /// or mesh of the model that has it.
    fn avatar_sources(&self, key: &str) -> (Vec<String>, String) {
        let is_part = |name: &str| {
            name == "skeleton"
                || name == "avatar"
                || name.starts_with("skeleton_")
                || name.starts_with("mesh_")
        };
        let model_key = match key.rsplit_once('/') {
            Some((model, part)) if is_part(part) => model,
            _ => key,
        };
        let model = self.models.get(model_key);
        let of_model = format!("{model_key}/avatar");
        let mut paths = vec![key, self.cooked_path_of(key)];
        if let Some(avatar) = model.and_then(|model| model.avatar_path.as_deref()) {
            paths.push(self.cooked_path_of(avatar));
            paths.push(avatar);
        }
        paths.push(self.cooked_path_of(&of_model));
        let mut files: Vec<String> = Vec::new();
        for path in paths {
            if path.ends_with(".json") && !files.iter().any(|known| known == path) {
                files.push(path.to_owned());
            }
        }
        let of_model = model.and_then(|model| model.skeleton_path.clone());
        let skeleton = of_model.unwrap_or_else(|| {
            if key.contains("/skeleton") {
                key.to_owned()
            } else {
                format!("{model_key}/skeleton")
            }
        });
        (files, skeleton)
    }
}

pub struct AssetManager {
    files: SharedFiles,
    state: RwLock<State>,
    counts: Arc<LoadCounts>,
    manifest_revision: AtomicU64,
    made_count: AtomicU64,
    reported_keys: Mutex<HashSet<String>>,
}

impl AssetManager {
    pub fn new(files: SharedFiles) -> Self {
        Self {
            files,
            state: RwLock::default(),
            counts: Arc::default(),
            manifest_revision: AtomicU64::new(0),
            made_count: AtomicU64::new(0),
            reported_keys: Mutex::default(),
        }
    }

    fn state(&self) -> RwLockReadGuard<'_, State> {
        self.state.read().unwrap_or_else(PoisonError::into_inner)
    }
    fn state_mut(&self) -> RwLockWriteGuard<'_, State> {
        self.state.write().unwrap_or_else(PoisonError::into_inner)
    }

    /// Reports each bad key once.
    fn check_key(&self, key: &str) -> Result<()> {
        let checked = check_asset_key(key);
        if let Err(error) = &checked {
            const MOST_REPORTED: usize = 256;
            let mut reported = self
                .reported_keys
                .lock()
                .unwrap_or_else(PoisonError::into_inner);
            if !key.is_empty() && reported.len() < MOST_REPORTED && reported.insert(key.to_owned())
            {
                log::error!("{error}");
            }
        }
        checked
    }

    pub fn files(&self) -> &SharedFiles {
        &self.files
    }

    /// Reads a manifest for the first time or again. An asset in use whose cooked file changed is swapped: its old
    /// leases are `Unloaded`, and the new one is ready. Without an error a manifest that failed changes nothing.
    pub fn load_manifest(&self, path: &str) -> Result<()> {
        let manifest = Manifest::read(self.files.as_ref(), path)?;
        let in_use = {
            let state = &mut *self.state_mut();
            let keys = state.keys_by_manifest.entry(path.to_owned()).or_default();
            let mut moved = Vec::new();
            for key in keys.assets.drain(..) {
                if !manifest.assets.contains_key(&key)
                    && let Some(gone) = state.cooked_assets.remove(&key)
                {
                    moved.push(MovedAsset {
                        key,
                        old_cooked_path: gone.path,
                    });
                }
            }
            for key in keys.models.drain(..) {
                if !manifest.models.contains_key(&key) {
                    state.models.remove(&key);
                }
            }
            for (key, asset) in manifest.assets {
                keys.assets.push(key.clone());
                let path = asset.path.clone();
                if let Some(old) = state.cooked_assets.insert(key.clone(), asset)
                    && old.path != path
                {
                    moved.push(MovedAsset {
                        key,
                        old_cooked_path: old.path,
                    });
                }
            }
            for (key, model) in manifest.models {
                keys.models.push(key.clone());
                state.models.insert(key, Arc::new(model));
            }
            state.avatars.retain(|_, known| known.is_made);
            state.tables.unload_failed();
            state.tables.unload_moved(&moved)
        };
        self.load_all_now(&in_use);
        self.manifest_revision.fetch_add(1, Ordering::Release);
        Ok(())
    }

    /// Goes on whenever a lease that is held may have become `Unloaded`.
    pub fn unload_revision(&self) -> u64 {
        self.manifest_revision() + self.made_count.load(Ordering::Acquire)
    }
    /// Moves with every manifest that was read: what was worked out from assets before it can be out of date.
    pub fn manifest_revision(&self) -> u64 {
        self.manifest_revision.load(Ordering::Acquire)
    }

    /// Another number once a manifest names another file for one of these assets, or other parts of a model.
    pub fn stamp_assets(&self, is_counted: impl Fn(&str) -> bool) -> u64 {
        let state = self.state();
        let assets = state.cooked_assets.iter();
        let assets = assets
            .filter(|(key, _)| is_counted(key))
            .map(|(key, asset)| hash_string64(&format!("{key} {}", asset.path)));
        let models = state.models.iter();
        let models = models.map(|(key, model)| hash_string64(&format!("{key} {model:?}")));
        // In any order.
        assets.chain(models).fold(0, u64::wrapping_add)
    }

    /// Loads in the background unless it is loaded already. A bad key gives a lease that has failed.
    pub fn load<T: LoadedAsset>(&self, key: &str) -> Lease<T> {
        if let Err(error) = self.check_key(key) {
            return Lease::failed(key, error);
        }
        if let Some(lease) = T::table(&self.state().tables).find(key) {
            return lease;
        }
        let (lease, new) = {
            let mut state = self.state_mut();
            let cooked_path = state.cooked_path_of(key).to_owned();
            let table = T::table_mut(&mut state.tables);
            table.find_or_add(key, &cooked_path, &self.files, &self.counts)
        };
        if let Some(slot) = new {
            blocking::spawn("asset.load", move || slot.load());
        }
        lease
    }

    /// Returns once the asset is loaded or that failed.
    pub fn load_now<T: LoadedAsset>(&self, key: &str) -> Lease<T> {
        let lease = self.load(key);
        lease.wait();
        lease
    }

    /// The size of a mesh and what else its header says, without its triangles when it is not loaded.
    pub fn read_mesh_header(&self, key: &str) -> Option<MeshHeader> {
        /// The header is the first thing after the table of the chunks.
        const START_BYTES: usize = 4096;
        if let Some(loaded) = Mesh::table(&self.state().tables).find_ready(key) {
            return Some(loaded.header);
        }
        let start = self.cooked_path(key).and_then(|file| {
            let start = self.files.read_start(&file, START_BYTES).ok()?;
            Container::parse(&start)
                .ok()?
                .record(chunk::MESH_HEADER)
                .ok()
        });
        start.or_else(|| Some(self.load_now::<Mesh>(key).get()?.header))
    }

    /// What the mesh gives off, if it does, without its loading.
    pub fn read_mesh_emission(&self, key: &str) -> Option<MeshEmission> {
        if let Some(loaded) = Mesh::table(&self.state().tables).find_ready(key) {
            return loaded.emission;
        }
        let bytes = self.files.read(&self.cooked_path(key)?).ok()?;
        let container = Container::parse(&bytes).ok()?;
        container.record(chunk::MESH_EMISSION).ok()
    }

    /// An asset made in memory, in place of what the key stood for so far.
    pub fn add_made<T: LoadedAsset>(&self, key: &str, data: T) -> Lease<T> {
        if let Err(error) = self.check_key(key) {
            return Lease::failed(key, error);
        }
        let made = T::table_mut(&mut self.state_mut().tables).add_made(key, data);
        self.made_count.fetch_add(1, Ordering::Release);
        made
    }

    /// Unloads what no lease holds and returns how many that were.
    pub fn unload_unused(&self) -> usize {
        self.state_mut().tables.unload_unused()
    }

    /// The cooked file of a key that a manifest lists.
    pub fn cooked_path(&self, key: &str) -> Option<String> {
        self.check_key(key).ok()?;
        Some(self.state().cooked_assets.get(key)?.path.clone())
    }
    /// Every key that a manifest lists, with its cooked file. The name of a cooked file says what it holds.
    pub fn list_cooked(&self) -> BTreeMap<String, String> {
        let state = self.state();
        let assets = state.cooked_assets.iter();
        assets
            .map(|(key, asset)| (key.clone(), asset.path.clone()))
            .collect()
    }
    /// The files that the listed assets were cooked from. An installed engine has only the cooked ones.
    pub fn list_sources(&self) -> BTreeSet<String> {
        let state = self.state();
        let is_model_part = |key: &str| {
            let mut ends = key.rmatch_indices('/');
            ends.any(|(end, _)| state.models.contains_key(&key[..end]))
        };
        let assets = state.cooked_assets.keys();
        let files = assets.filter(|key| !is_model_part(key));
        files.chain(state.models.keys()).cloned().collect()
    }
    pub fn cooked_kind(&self, key: &str) -> Option<AssetKind> {
        self.state().cooked_assets.get(key)?.kind
    }
    /// Several keys may name one cooked file.
    pub fn is_same_asset(&self, key: &str, other: &str) -> bool {
        let state = self.state();
        state.cooked_path_of(key) == state.cooked_path_of(other)
    }
    pub fn cooked_model(&self, key: &str) -> Option<Arc<CookedModel>> {
        self.state().models.get(key).cloned()
    }
    /// The models with a mesh and an avatar, in the order of their keys.
    pub fn humanoid_models(&self) -> Vec<Arc<CookedModel>> {
        let is_humanoid = |model: &&Arc<CookedModel>| {
            model.avatar_path.is_some()
                && model.skeleton_path.is_some()
                && model.nodes.iter().any(|node| node.mesh_path.is_some())
        };
        let state = self.state();
        let models = state.models.values().filter(is_humanoid);
        let mut humanoids: Vec<_> = models.cloned().collect();
        humanoids.sort_by(|a, b| a.logical_path.cmp(&b.logical_path));
        humanoids
    }

    /// The avatar that the key names, or that of the model whose skeleton or mesh it names. A skeleton without one gets
    /// an avatar from the names of its joints.
    pub fn find_or_load_avatar(&self, key: &str) -> Option<Arc<Avatar>> {
        self.check_key(key).ok()?;
        let (files, skeleton) = {
            let state = &mut *self.state_mut();
            let known = state.avatars.get(key);
            if let Some(known) = known.filter(|known| !known.awaits_skeleton) {
                return Some(known.avatar.clone());
            }
            let known = known.map(|known| known.avatar.clone());
            let (files, skeleton_key) = state.avatar_sources(key);
            let skeleton = state
                .find_ready_skeleton(key)
                .or_else(|| state.find_ready_skeleton(&skeleton_key));
            if let Some(waiting) = known {
                let skeleton =
                    skeleton.or_else(|| state.find_ready_skeleton(&waiting.skeleton_path));
                let Some(skeleton) = skeleton else {
                    return Some(waiting);
                };
                let mut avatar = (*waiting).clone();
                avatar.resolve_joints(&skeleton);
                return Some(state.keep_avatar(key, avatar, false));
            }
            (files, skeleton)
        };
        for file in &files {
            if let Some(avatar) = self.read_avatar(file, skeleton.as_deref()) {
                let awaits_skeleton = avatar.has_unresolved_joint();
                return Some(self.state_mut().keep_avatar(key, avatar, awaits_skeleton));
            }
        }
        let avatar = Avatar::from_joint_names(&*skeleton?);
        Some(self.state_mut().keep_avatar(key, avatar, false))
    }

    fn read_avatar(&self, file: &str, skeleton: Option<&Skeleton>) -> Option<Avatar> {
        let bytes = self.files.read(file);
        if bytes
            .as_ref()
            .is_err_and(|error| error.code == ErrorCode::NotFound)
        {
            return None;
        }
        let avatar = bytes.and_then(|bytes| Avatar::from_json_text(&bytes, skeleton));
        let mut avatar = avatar
            .inspect_err(|error| log::warn!("Humanoid avatar '{file}': {error}"))
            .ok()?;
        if skeleton.is_none()
            && let Some(named) = self.state().find_ready_skeleton(&avatar.skeleton_path)
        {
            avatar.resolve_joints(&named);
        }
        Some(avatar)
    }

    /// An avatar made in memory; it stays when manifests are read again.
    pub fn add_made_avatar(&self, key: &str, mut avatar: Avatar) {
        if self.check_key(key).is_ok() {
            key.clone_into(&mut avatar.logical_path);
            let known = KnownAvatar {
                avatar: Arc::new(avatar),
                is_made: true,
                awaits_skeleton: false,
            };
            self.state_mut().avatars.insert(key.to_owned(), known);
        }
    }

    /// Assets that load in the background now.
    pub fn loading_count(&self) -> usize {
        self.state().tables.count_loading()
    }

    pub fn inspect(&self) -> Json {
        let state = self.state();
        let mut report = json_object! {
            "manifest_routes": state.cooked_assets.len(),
            "model_prefabs": state.models.len(),
            "pending_async_loads": state.tables.count_loading(),
            "completed_async_loads": self.counts.completed.load(Ordering::Relaxed),
            "failed_loads": self.counts.failed.load(Ordering::Relaxed),
        };
        state.tables.add_counts(&mut report);
        report
    }
}

impl State {
    /// Two threads may read the same avatar at once. Both get the one that is kept first: characters share their clips
    /// only when they hold the same avatar.
    fn keep_avatar(&mut self, key: &str, mut avatar: Avatar, awaits_skeleton: bool) -> Arc<Avatar> {
        let kept = self.avatars.get(key);
        if let Some(kept) = kept.filter(|kept| awaits_skeleton || !kept.awaits_skeleton) {
            return kept.avatar.clone();
        }
        key.clone_into(&mut avatar.logical_path);
        let avatar = Arc::new(avatar);
        let known = KnownAvatar {
            avatar: avatar.clone(),
            is_made: false,
            awaits_skeleton,
        };
        self.avatars.insert(key.to_owned(), known);
        avatar
    }
}
