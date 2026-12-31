//! Reads content files again that change while the engine runs.

use std::collections::BTreeMap;
use std::path::Path;

use log::{info, warn};
use plana_ai::behavior::BehaviorService;
use plana_anim::engine::AnimationEngine;
use plana_asset::asset_manager::AssetManager;
use plana_core::asset_path::VECTOR_IMAGE_SUFFIX;
use plana_core::error::Result;
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_library::{JsonDocument, JsonLibrary};
use plana_core::json_object;
use plana_core::scene_files::{ENTITY_SUFFIX, entity_folder_of, list_files_of};
use plana_platform::disk::path_text;
use plana_platform::file_system::FileSystem;
use plana_platform::file_watcher::{FileChange, FileWatcher};
use plana_render_extract::{ParticleEngine, RenderExtractor, parse_cube_lut};
use plana_world::tuning_file::{
    empty_tuning_file, find_tuning_by_file_path, find_unsaved_tuning_fields, tuning_file_path,
};
use plana_world::world::World;

use super::Runtime;
use super::graphics::is_shader_file;
use super::particle_edits::is_effect_file;
use crate::asset_cooking::find_cooker;
use crate::asset_recooker::{AssetRecooker, CookOutcome, CookedSource};
use crate::config::{ENGINE_MANIFEST, GAME_MANIFEST};
use crate::sequences::SequenceService;
use crate::sounds::SoundPlayer;

/// The content files in use, and what is wrong with them.
#[derive(Default)]
pub(super) struct WatchedContent {
    /// `None` in an engine that reads no file again.
    watcher: Option<FileWatcher>,
    manifests: Vec<String>,
    problems: BTreeMap<String, String>,
    reads_all_next_frame: bool,
    files_of_full_reload: Option<u32>,
    recookers: Vec<AssetRecooker>,
}

impl WatchedContent {
    pub fn inspect_watcher(&self) -> Json {
        self.watcher
            .as_ref()
            .map_or(Json::Null, FileWatcher::inspect)
    }
    pub fn new(files: &FileSystem) -> Self {
        let mut watcher = FileWatcher::default();
        for any_file in ["engine://any", "game://any"] {
            let place = files.resolve_mounted_write_path(any_file);
            if let Some(folder) = place.as_deref().and_then(Path::parent) {
                watcher.watch_folder(folder);
            }
        }
        Self {
            watcher: Some(watcher),
            ..Self::default()
        }
    }

    /// Watches it from then on, also when it does not load.
    pub fn load_manifest(
        &mut self,
        path: &str,
        files: &FileSystem,
        assets: &AssetManager,
    ) -> Result<()> {
        if !self.reads_manifest(path) {
            self.manifests.push(path.to_owned());
        }
        self.watch(files, path);
        assets.load_manifest(path)
    }

    fn reads_manifest(&self, path: &str) -> bool {
        self.manifests.iter().any(|known| known == path)
    }

    /// From its content of now on. A file inside a `.pak` never changes.
    pub fn watch(&mut self, files: &FileSystem, path: &str) {
        let (Some(watcher), Some(place)) = (&mut self.watcher, files.find_loose_file(path)) else {
            return;
        };
        if let Err(error) = watcher.watch_file(path, &place) {
            warn!("Hot reload does not watch '{path}': {}", error.message);
        }
    }

    /// The files of the scene, and those that others add to it. Lets go of files that it no longer has.
    pub fn watch_scene_files(&mut self, files: &FileSystem, scene: &str) {
        // Else each file of a large level would be looked up for nothing.
        let Some(watcher) = &mut self.watcher else {
            return;
        };
        if let Some(folder) = entity_folder_of(scene) {
            watcher.unwatch_folder(&folder);
        }
        for path in list_files_of(files, scene) {
            self.watch(files, &path);
        }
        if let (Some(watcher), Some(folder), Some(header)) = (
            &mut self.watcher,
            entity_folder_of(scene),
            files.find_loose_file(scene),
        ) {
            watcher.watch_new_files(&folder, &header.with_extension(""), ENTITY_SUFFIX);
        }
    }
    pub fn unwatch_scene_files(&mut self, scene: &str) {
        let Some(watcher) = &mut self.watcher else {
            return;
        };
        watcher.unwatch_file(scene);
        if let Some(folder) = entity_folder_of(scene) {
            watcher.unwatch_folder(&folder);
        }
    }

    /// The sources of the game and the engine, whose cooked files the manifests then name.
    fn watch_asset_sources(&mut self, files: &FileSystem, cooker: &Path) {
        for (key_start, manifest) in [("game://", GAME_MANIFEST), ("engine://", ENGINE_MANIFEST)] {
            let place = files.resolve_mounted_write_path(manifest);
            let Some(content) = place.as_deref().and_then(|place| place.parent()?.parent()) else {
                continue;
            };
            info!(
                "Changed models, textures and sounds in '{}' are cooked and swapped",
                path_text(content)
            );
            let recooker = AssetRecooker::new(cooker, content, key_start);
            self.recookers.push(recooker);
        }
    }

    pub fn find_problem(&self, path: &str) -> Option<&str> {
        self.problems.get(path).map(String::as_str)
    }
    pub fn note_problem(&mut self, path: &str, problem: &str) {
        self.problems.insert(path.to_owned(), problem.to_owned());
    }
    pub fn forget_problem(&mut self, path: &str) {
        self.problems.remove(path);
    }

    pub fn report_reload(&mut self, kind: &str, path: &str, loaded: &Result<()>) {
        match loaded {
            Ok(()) => {
                self.forget_problem(path);
                info!("Live-reloaded {kind} '{path}'");
            }
            Err(error) => {
                self.note_problem(path, &error.message);
                warn!(
                    "{kind} '{path}' reload failed, kept the old one: {}",
                    error.message
                );
            }
        }
    }
}

/// Files that a module reads when something names them.
trait ReadFiles {
    fn kind(&self) -> &'static str;
    fn contains(&self, path: &str) -> bool;
    fn set_json(&mut self, path: &str, root: &Json) -> Result<()>;
    fn take_newly_read_paths(&mut self, files: &dyn Files) -> Vec<String>;
}

impl<T: JsonDocument> ReadFiles for JsonLibrary<T> {
    fn kind(&self) -> &'static str {
        T::NAME
    }
    fn contains(&self, path: &str) -> bool {
        self.contains(path)
    }
    fn set_json(&mut self, path: &str, root: &Json) -> Result<()> {
        self.set_json(path, root)
    }
    fn take_newly_read_paths(&mut self, files: &dyn Files) -> Vec<String> {
        self.read_appeared_files(files);
        self.take_newly_read_paths()
    }
}

fn for_each_library(world: &mut World, mut visit: impl FnMut(&mut dyn ReadFiles)) {
    if let Some(service) = world.service_mut::<BehaviorService>() {
        visit(&mut service.behaviors);
    }
    if let Some(engine) = world.service_mut::<AnimationEngine>() {
        visit(&mut engine.graphs);
    }
    if let Some(player) = world.service_mut::<SoundPlayer>() {
        visit(&mut player.cues);
    }
    if let Some(engine) = world.service_mut::<ParticleEngine>() {
        visit(&mut engine.simulation.effects);
    }
    if let Some(service) = world.service_mut::<SequenceService>() {
        visit(&mut service.sequences);
    }
}

impl Runtime {
    /// Why each file that is broken or gone is not in use as it is, by path; a file leaves once it loads.
    pub fn file_problems(&self) -> &BTreeMap<String, String> {
        &self.content.problems
    }

    /// The next frame reads every file in use again and tries the assets that did not cook once more.
    pub fn reload_all_files(&mut self) {
        self.content.reads_all_next_frame = true;
    }
    /// How many files the asked reload took in, once it ran.
    pub fn take_full_reload_count(&mut self) -> Option<u32> {
        self.content.files_of_full_reload.take()
    }

    /// Loads a cooked asset manifest, which swaps the assets it changes.
    pub fn load_asset_manifest(&mut self, path: &str) -> Result<()> {
        self.content.load_manifest(path, &self.files, &self.assets)
    }

    pub(super) fn watch_tuning_files(&mut self) {
        for slot in self.world.tunings() {
            self.content.watch(&self.files, &tuning_file_path(slot));
        }
    }

    pub(super) fn take_in_changed_files(&mut self) {
        let is_full_reload = std::mem::take(&mut self.content.reads_all_next_frame);
        if is_full_reload {
            let recookers = self.content.recookers.iter_mut();
            recookers.for_each(AssetRecooker::retry_failed);
        }
        let has_cooked = self.take_in_cooked_sources();
        let reloaded = self.reload_changed_files(is_full_reload);
        self.stats.files_reloaded += u64::from(reloaded);
        if is_full_reload {
            self.reload_all_manifests(reloaded);
        }
        if is_full_reload || has_cooked || reloaded > 0 {
            self.drop_cooked_material_looks();
        }
    }

    fn reload_all_manifests(&mut self, reloaded: u32) {
        let mut manifests_reloaded = 0;
        for manifest in &self.content.manifests {
            match self.assets.load_manifest(manifest) {
                Ok(()) => manifests_reloaded += 1,
                Err(error) => warn!("Reload all kept the old asset manifest: {}", error.message),
            }
        }
        self.content.files_of_full_reload = Some(reloaded);
        info!(
            "Reload all: {reloaded} changed file(s) reloaded, {manifests_reloaded} asset manifest(s) reloaded"
        );
    }

    /// Returns whether a source was cooked.
    fn take_in_cooked_sources(&mut self) -> bool {
        let recookers = self.content.recookers.iter_mut();
        let cooked: Vec<CookedSource> = recookers.flat_map(AssetRecooker::update).collect();
        let has_cooked = !cooked.is_empty();
        for source in cooked {
            let cooked = match source.outcome {
                CookOutcome::Cooked => Ok(()),
                CookOutcome::Failed(error) => Err(error),
                CookOutcome::Gone => {
                    self.content.forget_problem(&source.key);
                    continue;
                }
            };
            self.content.report_reload("asset", &source.key, &cooked);
            let manifest = if source.key.starts_with("game://") {
                GAME_MANIFEST
            } else {
                ENGINE_MANIFEST
            };
            // The first cooked asset of all: no manifest was there to watch.
            if cooked.is_ok() && !self.content.reads_manifest(manifest) {
                let loaded = self.load_asset_manifest(manifest);
                let kind = "cooked asset manifest";
                self.content.report_reload(kind, manifest, &loaded);
            }
        }
        has_cooked
    }

    pub fn inspect_hot_reload(&self) -> Json {
        let mut failed = Json::array();
        for (path, problem) in &self.content.problems {
            failed.push(json_object! { "path": path.as_str(), "error": problem.as_str() });
        }
        let cooking_of = |key_start| {
            let mut recookers = self.content.recookers.iter();
            let recooker = recookers.find(|recooker| recooker.key_start() == key_start);
            recooker.map_or(Json::Null, AssetRecooker::inspect)
        };
        json_object! {
            "failed": failed,
            "asset_cooking": cooking_of("game://"),
            "engine_asset_cooking": cooking_of("engine://"),
        }
    }

    pub(super) fn watch_asset_sources(&mut self) {
        let cooker = self.config.asset_cooker.clone();
        let cooker = cooker.or_else(|| self.config.has_window().then(find_cooker)?);
        if self.config.hot_reload
            && let Some(cooker) = cooker
        {
            self.content.watch_asset_sources(&self.files, &cooker);
        }
    }

    fn reload_changed_files(&mut self, is_full_reload: bool) -> u32 {
        self.watch_newly_read_files();
        // Without a window a test may write and step at once, before the system tells of the write.
        let reads_all = is_full_reload || !self.config.has_window();
        let changes = match &mut self.content.watcher {
            None => return 0,
            Some(watcher) if reads_all => watcher.read_all_for_changes(),
            Some(watcher) => watcher.take_changes(),
        };
        let (shaders, changes): (Vec<_>, Vec<_>) = changes
            .into_iter()
            .partition(|change| is_shader_file(&change.content_path));
        for change in shaders {
            self.reload_shader(change.content_path);
        }
        let (of_scene, changes): (Vec<_>, Vec<_>) = changes
            .into_iter()
            .partition(|change| self.is_of_open_scene(&change.content_path));
        let mut reloaded = u32::from(self.take_in_reloaded_shaders());
        for change in changes {
            reloaded += u32::from(self.take_in_change(change));
        }
        if !of_scene.is_empty() {
            reloaded += u32::from(self.take_in_scene_changes(&of_scene));
        }
        reloaded
    }

    fn watch_newly_read_files(&mut self) {
        let Some(watcher) = &self.content.watcher else {
            return;
        };
        let mut paths = self.world.prefabs.take_newly_read();
        paths.extend(self.surface_code_paths());
        paths.extend(self.color_table_path().map(str::to_owned));
        paths.extend(self.ui_images().take_newly_read_paths(&self.files));
        for_each_library(&mut self.world, |library| {
            paths.extend(library.take_newly_read_paths(&*self.files));
        });
        // Watching again would miss a change since the last frame, such as of a base that many variants read.
        paths.retain(|path| !watcher.is_watching(path));
        for path in paths {
            self.content.watch(&self.files, &path);
        }
    }

    fn color_table_path(&self) -> Option<&str> {
        let extractor = self.world.service::<RenderExtractor>()?;
        Some(extractor.color_lut_path()?.as_str())
    }

    /// The scene is read again once, however many of its files changed.
    fn take_in_scene_changes(&mut self, changes: &[FileChange]) -> bool {
        let scene = self.scene.path_or_empty().to_owned();
        let is_removed =
            |change: &FileChange| change.content_path == scene && change.content.is_none();
        if changes.iter().any(is_removed) {
            self.take_in_removal(&scene);
            return false;
        }
        let loaded = self.reload_open_scene();
        self.content.report_reload("scene", &scene, &loaded);
        if loaded.is_ok() {
            self.recorder.note_hot_reload();
        }
        loaded.is_ok()
    }

    /// Returns whether the file is in use with its new content.
    fn take_in_change(&mut self, change: FileChange) -> bool {
        let path = change.content_path;
        let Some(content) = change.content else {
            self.take_in_removal(&path);
            return false;
        };
        if self.color_table_path() == Some(&path) {
            // The next picture reads it.
            let table = parse_cube_lut(&String::from_utf8_lossy(&content));
            let loaded = table.map(drop);
            self.content.report_reload("color table", &path, &loaded);
            return loaded.is_ok();
        }
        if path.ends_with(VECTOR_IMAGE_SUFFIX) {
            let images = self.ui_images();
            let Some(loaded) = images.reload(&self.files, &path, &content) else {
                return false;
            };
            self.content.report_reload("UI image", &path, &loaded);
            return loaded.is_ok();
        }
        let tuning = find_tuning_by_file_path(&self.world, &path).map(|slot| slot.name);
        let root = match Json::parse(&content) {
            Ok(root) => root,
            Err(error) => {
                if let Some(tuning) = tuning {
                    self.world
                        .note_tuning_file_error(tuning, error.message.clone());
                }
                self.content.report_reload("JSON", &path, &Err(error));
                return false;
            }
        };
        let Some((kind, loaded)) = self.reload_file(&path, &root, tuning) else {
            return false;
        };
        self.content.report_reload(kind, &path, &loaded);
        if loaded.is_ok() && tuning.is_none() {
            self.recorder.note_hot_reload();
        }
        loaded.is_ok()
    }

    /// Returns what the file is; `None` when nothing uses it any more.
    fn reload_file(
        &mut self,
        path: &str,
        root: &Json,
        tuning: Option<&'static str>,
    ) -> Option<(&'static str, Result<()>)> {
        if is_effect_file(path) {
            let is_in_use = self.effect_library().contains(path);
            return is_in_use.then(|| ("Particle effect", self.reload_effect_file(path, root)));
        }
        if self.scene_path() == Some(path) {
            let loaded = self.reload_open_scene();
            return Some((
                "prefab",
                loaded.and_then(|()| self.refresh_prefab(path, root)),
            ));
        }
        if self
            .bases_of_open_prefab()
            .iter()
            .any(|base| base.as_str() == path)
        {
            let loaded = self.reload_open_scene();
            let loaded = loaded.and_then(|()| self.refresh_prefab(path, root));
            return Some(("base prefab", loaded));
        }
        if let Some(reloaded) = self.reload_ui_file(path, root) {
            return Some(reloaded);
        }
        if self.content.reads_manifest(path) {
            return Some(("cooked asset manifest", self.assets.load_manifest(path)));
        }
        let mut loaded = None;
        for_each_library(&mut self.world, |library| {
            if loaded.is_none() && library.contains(path) {
                loaded = Some((library.kind(), library.set_json(path, root)));
            }
        });
        if loaded.is_some() {
            return loaded;
        }
        if self.world.prefabs.contains(path) {
            return Some(("Prefab", self.reload_prefab_under_edits(path, root)));
        }
        tuning.map(|name| ("tuning", self.reload_tuning(name, root)))
    }

    fn take_in_removal(&mut self, path: &str) {
        let tuning = find_tuning_by_file_path(&self.world, path).map(|slot| slot.name);
        let Some(tuning) = tuning else {
            let problem = "the file is gone; what was read of it is still shown";
            self.content.note_problem(path, problem);
            warn!("'{path}' is gone; what was read of it is still shown");
            return;
        };
        warn!("'{path}' is gone; its values are the defaults now");
        if let Err(error) = self.reload_tuning(tuning, &empty_tuning_file()) {
            self.content.note_problem(path, &error.message);
        }
    }

    fn reload_tuning(&mut self, name: &str, file: &Json) -> Result<()> {
        let slot = self.world.find_tuning(name);
        let unsaved = slot.map(|slot| find_unsaved_tuning_fields(&self.world, slot));
        if let Err(error) = self.replace_tuning(name, file) {
            self.world
                .note_tuning_file_error(name, error.message.clone());
            return Err(error);
        }
        self.world.mark_tuning_saved(name);
        let Some(unsaved) = unsaved.filter(|unsaved| !unsaved.is_empty()) else {
            return Ok(());
        };
        info!("Tuning '{name}' keeps its unsaved values over the ones its file now has");
        self.patch_tuning(name, &unsaved)
    }
}
