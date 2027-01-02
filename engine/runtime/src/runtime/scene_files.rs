//! The files of the open scene: saves the edits into them, and takes over what someone else changed in them.

use log::{info, warn};
use plana_core::asset_path::{PREFAB_SUFFIX, PrefabPath, SCENE_SUFFIX};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::reflect::FieldFilter;
use plana_core::scene_files::{read_scene, scene_of_entity_file, write_scene_changes};
use plana_core::uuid::Uuid;
use plana_physics::teleports::teleport_to_edited_transform;
use plana_world::components::ChildOf;
use plana_world::entity::EntityId;
use plana_world::links::uuid_of_entry;
use plana_world::prefab::PrefabTemplate;
use plana_world::prefab::authoring::{
    EditedScene, PrefabFileChange, apply_instance_edits, put_edits_into_scene, take_instance_edits,
    take_prefab_file_changes,
};
use plana_world::prefab::variant::{
    check_variants, is_variant_file, list_base_prefabs, make_prefab_file, read_whole_prefab,
};
use plana_world::scene::edits::{EntityEdits, SceneEditSet};
use plana_world::scene::{apply_world_difference, hot_reload_scene, to_file_form};
use plana_world::world::World;

use super::Runtime;
use super::particle_edits::is_effect_file;
use super::scenes::SceneFile;
use crate::recording::SceneText;

/// What a save wrote besides the scene file, and could not write.
#[derive(Default)]
pub struct SavedScene {
    /// Edited entities that the file no longer has.
    pub skipped: Vec<Uuid>,
    /// The files of the prefabs whose instances were changed.
    pub prefabs: Vec<PrefabFileChange>,
}

/// A scene file (`None`: made empty) and the edits it does not have yet.
pub struct UnsavedScene<'a> {
    pub path: Option<&'a str>,
    pub edits: &'a SceneEditSet,
}

/// The open scene without its unsaved edits.
pub(super) struct SceneInFiles {
    file_revision: u64,
    /// `None` when the file cannot be read.
    world: Option<World>,
}

pub(super) fn is_prefab_file(path: &str) -> bool {
    path.ends_with(PREFAB_SUFFIX)
}

/// The first entity that the scene file holds and nothing holds up.
pub(super) fn find_authored_root(world: &World) -> Option<EntityId> {
    let is_root = |&entity: &EntityId| {
        let parent = world.get::<ChildOf>(entity);
        parent.is_none_or(|child_of| child_of.parent.is_none())
            && !world.is_spawned_at_runtime(entity)
    };
    world.entities().all().into_iter().find(is_root)
}

fn record_place(world: &World, entity: EntityId, edits: &mut SceneEditSet) {
    edits.record_fields(world, entity, "ChildOf", &["parent"]);
    edits.record_fields(
        world,
        entity,
        "Transform",
        &["position", "rotation", "scale"],
    );
}

fn components_of(file: &Json, uuid: Uuid) -> &Json {
    let entries = file["entities"].elements();
    let entry = entries
        .iter()
        .find(|entry| uuid_of_entry(entry) == Some(uuid));
    entry.map_or(&Json::Null, |entry| &entry["components"])
}

/// Someone changed in the file what the person has changed here too; the next save writes over it.
fn warn_about_hidden_changes(old: &Json, new: &Json, edits: &SceneEditSet) {
    for (uuid, entity) in edits.iter() {
        let (old, new) = (components_of(old, uuid), components_of(new, uuid));
        for (component, fields) in &entity.changed_fields {
            for field in fields.members().keys() {
                if old[component][field] != new[component][field] {
                    warn!(
                        "The scene file has another {component}.{field} of entity {uuid} now, but your unsaved one \
                         stays; saving writes over the file's"
                    );
                }
            }
        }
    }
}

impl Runtime {
    /// The text of a scene with all its entities, of a prefab or of an effect. A variant is edited as a whole, with the
    /// parts of its base prefab in the text.
    pub(super) fn read_scene_text(&self, path: &str) -> Result<String> {
        if !is_prefab_file(path) && !is_effect_file(path) {
            return Ok(read_scene(&*self.files, path)?.to_canonical_text());
        }
        let bytes = self.files.read(path)?;
        let text = String::from_utf8_lossy(&bytes).into_owned();
        if is_effect_file(path) {
            return Ok(text);
        }
        let root = Json::parse(text.as_bytes()).context(format!("'{path}' is not valid JSON"))?;
        if !is_variant_file(&root) {
            return Ok(text);
        }
        let prefab = PrefabPath::from_text(path);
        let whole = read_whole_prefab(&self.world, &*self.files, &prefab, &root);
        Ok(whole
            .context(format!("prefab '{path}'"))?
            .to_canonical_text())
    }

    pub(super) fn check_prefab_file(&self, path: &str, root: &Json) -> Result<()> {
        if is_prefab_file(path) {
            let prefab = PrefabPath::from_text(path);
            PrefabTemplate::read_json(&self.world, &*self.files, &prefab, root)
                .context(format!("prefab '{path}'"))?;
        }
        Ok(())
    }

    pub(super) fn bases_of_open_prefab(&self) -> Vec<PrefabPath> {
        let path = self.scene.path_or_empty();
        if is_prefab_file(path) {
            list_base_prefabs(&*self.files, &PrefabPath::from_text(path))
        } else {
            Vec::new()
        }
    }

    pub(super) fn watch_open_scene(&mut self) {
        let path = self.scene.path_or_empty().to_owned();
        self.content.forget_problem(&path);
        self.content.watch_scene_files(&self.files, &path);
        for base in self.bases_of_open_prefab() {
            self.content.watch(&self.files, base.as_str());
        }
    }

    /// Prefabs and effects stay watched: the next scene may use the one that was open by itself.
    pub(super) fn unwatch_closed_scene(&mut self, path: &str) {
        if !self.world.prefabs.contains(path) && !self.effect_library().contains(path) {
            self.content.unwatch_scene_files(path);
        }
    }

    /// Not for a prefab or an effect that is open by itself.
    pub(super) fn is_of_open_scene(&self, path: &str) -> bool {
        let Some(open) = self
            .scene_path()
            .filter(|open| open.ends_with(SCENE_SUFFIX))
        else {
            return false;
        };
        open == path || scene_of_entity_file(path).is_some_and(|scene| scene == open)
    }

    /// The open scene, its file as last read, with these edits on it.
    pub(super) fn scene_with_edits(&self, edits: &SceneEditSet) -> Result<EditedScene> {
        Ok(self.put_edits(self.scene_as_last_read()?, edits))
    }
    pub(super) fn put_edits(&self, file: SceneFile, edits: &SceneEditSet) -> EditedScene {
        put_edits_into_scene(&self.world, &*self.files, file.root, edits.clone())
    }

    /// The open scene as its file is now.
    fn read_open_scene_file(&self) -> Result<SceneFile> {
        let Some(path) = self.scene_path() else {
            return self.scene_as_last_read();
        };
        let read = self.read_scene_text(path);
        if let Err(error) = &read
            && error.code == ErrorCode::NotFound
        {
            let message = format!(
                "loaded scene file can no longer be read ({}); restore it, or save the scene under another name",
                error.message
            );
            return Err(Error::new(error.code, message));
        }
        read.and_then(|text| self.scene_file(Some(path.to_owned()), text))
            .context(format!(
                "scene file '{path}' cannot be used any more; fix it, or save the scene under another name"
            ))
    }

    /// The scene as its file has it now, without the unsaved edits.
    pub fn read_saved_scene(&self) -> Result<World> {
        let file = self.read_open_scene_file()?;
        self.make_scratch_world(&file.root, &SceneEditSet::default())
    }

    /// The same, kept until a file is written or loaded; `None` when the scene file cannot be read.
    pub fn find_saved_scene(&mut self) -> Option<&World> {
        let file_revision = self.scene.edits.file_revision();
        let kept = self.scene.in_files.take();
        let current = kept.filter(|kept| kept.file_revision == file_revision);
        let current = current.unwrap_or_else(|| SceneInFiles {
            file_revision,
            world: self.read_saved_scene().ok(),
        });
        self.scene.in_files.insert(current).world.as_ref()
    }

    /// Drops from the edits of these entities what the scene file holds already.
    pub fn forget_unchanged_edits(&mut self, entities: impl IntoIterator<Item = Uuid>) {
        self.find_saved_scene();
        let in_files = self.scene.in_files.as_ref();
        if let Some(saved) = in_files.and_then(|in_files| in_files.world.as_ref()) {
            for uuid in entities {
                self.scene.edits.forget_unchanged(saved, uuid);
            }
        }
    }

    /// Patches components as an edit: a changed Transform is a jump and not a movement.
    pub fn edit_components(
        &mut self,
        entity: EntityId,
        components: &Json,
        filter: FieldFilter,
    ) -> Result<()> {
        self.world
            .patch_components_json(entity, components, filter)?;
        if let Some(transform) = components.get("Transform") {
            if let Some(prefab) = self.world.get_mut::<plana_world::prefab::Prefab>(entity) {
                prefab.placement.rotation |= transform.contains("rotation");
                prefab.placement.scale |= transform.contains("scale");
            }
            teleport_to_edited_transform(&mut self.world, entity);
        }
        self.world.sync_transforms();
        Ok(())
    }

    /// Goes from the open scene's edits to these: the world gets only what differs, so what the game did stays.
    pub fn change_scene_edits_to(&mut self, edits: SceneEditSet) -> Result<()> {
        let now = self.scene_with_edits(&self.scene.edits)?;
        let next = self.scene_with_edits(&edits)?;
        self.with_whole_level(|runtime| {
            for moved in runtime.apply_scene_difference(&now, &next)? {
                teleport_to_edited_transform(&mut runtime.world, moved);
            }
            runtime.world.sync_transforms();
            Ok(())
        })?;
        self.scene.edits = edits;
        Ok(())
    }

    /// Returns the entities it moved.
    fn apply_scene_difference(
        &mut self,
        from: &EditedScene,
        to: &EditedScene,
    ) -> Result<Vec<EntityId>> {
        let from = self.make_scratch_world(&from.scene, &from.instance_edits)?;
        let to = self.make_scratch_world(&to.scene, &to.instance_edits)?;
        apply_world_difference(&mut self.world, &from, &to)
    }

    /// The scenes with edits: two when the game went on to another scene than its play began in, the one that stopping
    /// returns to first.
    pub fn unsaved_scenes(&self) -> Vec<UnsavedScene<'_>> {
        let left = self.play_start.as_ref().map(|start| UnsavedScene {
            path: start.scene.as_deref(),
            edits: &start.scene_edits,
        });
        let open = UnsavedScene {
            path: self.scene_path(),
            edits: &self.scene.edits,
        };
        let scenes = left.into_iter().chain([open]);
        scenes.filter(|scene| !scene.edits.is_empty()).collect()
    }

    /// These entities and the edits that a save of them has to save too.
    pub fn collect_with_save_dependencies(&self, entities: &[Uuid]) -> Result<Vec<Uuid>> {
        let file = self.read_open_scene_file()?;
        let edits = &self.scene.edits;
        Ok(edits.collect_with_save_dependencies(&file.root, entities))
    }

    /// The prefab files that a save of these edits writes; none where the save fails, which tells why.
    pub fn prefab_files_of_save(&self, mut edits: SceneEditSet) -> Vec<PrefabPath> {
        let changes = take_prefab_file_changes(&self.world, &*self.files, &mut edits);
        let changes = changes.unwrap_or_default();
        changes.into_iter().map(|change| change.prefab).collect()
    }

    fn is_open_scene_file(&self, path: &str) -> bool {
        self.scene_path().is_some_and(|open| {
            let place_of = |path| self.files.resolve_write_path(path);
            open == path || place_of(open) == place_of(path)
        })
    }

    /// Writes the scene with its edits, and the prefab files whose instances were edited.
    pub fn save_scene(&mut self, path: &str) -> Result<SavedScene> {
        self.save_edits(path, None)
    }
    /// Writes only the edits of these entities and what depends on them.
    pub fn save_entities(&mut self, path: &str, entities: &[Uuid]) -> Result<SavedScene> {
        self.save_edits(path, Some(entities))
    }

    fn save_edits(&mut self, path: &str, only: Option<&[Uuid]>) -> Result<SavedScene> {
        if let Some(effect) = self.find_open_effect().map(str::to_owned) {
            self.save_effect(&effect, path)?;
            return Ok(SavedScene::default());
        }
        // Before anything is written: the prefab files of changed instances go first.
        self.check_can_save_to(path)?;
        let is_open_file = self.is_open_scene_file(path);
        let mut root = match self.read_open_scene_file() {
            Err(_) if !is_open_file => self.scene_as_last_read()?,
            read => read?,
        }
        .root;
        let in_files = is_open_file.then(|| root.clone());
        let mut saved: Vec<Uuid> = match only {
            None => self.scene.edits.iter().map(|(uuid, _)| uuid).collect(),
            Some(picked) => {
                let edits = &self.scene.edits;
                edits.collect_with_save_dependencies(&root, picked)
            }
        };
        let mut unsaved = self.scene.edits.clone();
        let mut of_scene = SceneEditSet::default();
        for &uuid in &saved {
            of_scene.set(uuid, unsaved.find(uuid).cloned().unwrap_or_default());
            unsaved.set(uuid, EntityEdits::default());
        }
        let prefabs = take_prefab_file_changes(&self.world, &*self.files, &mut of_scene)?;
        let unsaved = take_instance_edits(&self.world, &*self.files, &mut unsaved);
        for moved in self.write_prefab_files(&prefabs)? {
            if (only.is_none() || saved.contains(&moved))
                && let Some(entity) = self.world.entities().find_by_uuid(moved)
            {
                record_place(&self.world, entity, &mut of_scene);
                saved.push(moved);
            }
        }
        for &uuid in &saved {
            let left = of_scene.find(uuid).cloned().unwrap_or_default();
            self.scene.edits.set(uuid, left);
        }
        if !prefabs.is_empty() {
            self.scene.edits.note_files_written();
            self.reapply_instance_edits(&unsaved)?;
        }

        let skipped = of_scene.apply_to(&mut root);
        let root = self.to_saved_file(path, root)?;
        if is_prefab_file(path) {
            let text = root.to_canonical_text();
            self.files.write(path, &text).context("prefab")?;
        } else {
            let in_files = in_files.map(|mut scene| {
                to_file_form(&self.world, &mut scene, "");
                scene
            });
            write_scene_changes(&*self.files, path, in_files.as_ref(), &root).context("scene")?;
        }
        if is_open_file {
            for uuid in saved.into_iter().filter(|uuid| !skipped.contains(uuid)) {
                self.scene.edits.set(uuid, EntityEdits::default());
            }
            self.scene.edits.note_files_written();
            self.reread_open_scene_text();
        }
        self.refresh_prefab(path, &root)?;
        Ok(SavedScene { skipped, prefabs })
    }

    fn check_can_save_to(&self, path: &str) -> Result<()> {
        let open = self.scene.path_or_empty();
        let suffix = if is_prefab_file(open) {
            PREFAB_SUFFIX
        } else {
            SCENE_SUFFIX
        };
        if !path.ends_with(suffix) {
            bail!(
                "a scene is saved as .scene.json and a prefab as .prefab.json, so '{path}' has the wrong name"
            );
        }
        let problem = self.content.find_problem(open);
        if let Some(problem) = problem
            && self.is_open_scene_file(path)
            && self.files.exists(path)
        {
            let message = format!(
                "'{open}' changed outside and could not be loaded, so what is on the screen is not what it holds; \
                 repair it, or save to another path: {problem}"
            );
            return Err(Error::refused(message));
        }
        Ok(())
    }

    /// The scene in the form of its file; a variant again without what its base holds.
    fn to_saved_file(&self, path: &str, mut root: Json) -> Result<Json> {
        let open = self.scene.path_or_empty();
        if is_prefab_file(open) {
            let open_prefab = PrefabPath::from_text(open);
            root = make_prefab_file(&self.world, &*self.files, &open_prefab, root)
                .context(format!("prefab '{open}'"))?;
            let is_open_file = self.is_open_scene_file(path);
            let target = PrefabPath::from_text(if is_open_file { open } else { path });
            check_variants(&self.world, &*self.files, &target, &root)?;
        } else {
            to_file_form(&self.world, &mut root, "");
        }
        self.check_prefab_file(path, &root)?;
        Ok(root)
    }

    /// Our own write is no change from outside.
    fn reread_open_scene_text(&mut self) {
        let path = self.scene.path_or_empty().to_owned();
        match self.read_scene_text(&path) {
            Ok(text) => self.scene.text = text.into(),
            Err(error) => warn!(
                "'{path}' cannot be read back after it was saved: {}",
                error.message
            ),
        }
        self.content.watch_scene_files(&self.files, &path);
    }

    /// The open scene goes on in the file it was just saved to under another name, with these edits still unsaved.
    pub fn continue_scene_in(&mut self, path: &str, unsaved: &[Uuid]) {
        let left = self.scene.path.replace(path.to_owned());
        if let Some(start) = &mut self.play_start
            && start.scene == left
        {
            start.scene = self.scene.path.clone();
        }
        self.viewer_places.continue_scene_in(left.as_deref(), path);
        self.unwatch_closed_scene(left.as_deref().unwrap_or_default());
        let edits = &mut self.scene.edits;
        let saved: Vec<_> = edits.iter().map(|(uuid, _)| uuid).collect();
        for uuid in saved.into_iter().filter(|uuid| !unsaved.contains(uuid)) {
            edits.set(uuid, EntityEdits::default());
        }
        edits.note_files_written();
        self.reread_open_scene_text();
    }

    /// Returns what hung under parts that are gone.
    fn write_prefab_files(&mut self, prefabs: &[PrefabFileChange]) -> Result<Vec<Uuid>> {
        let mut moved = Vec::new();
        for change in prefabs {
            let text = change.new_file.to_canonical_text();
            self.files
                .write(change.prefab.as_str(), &text)
                .context("prefab")?;
            self.content.watch(&self.files, change.prefab.as_str());
            moved.extend(self.reload_prefab(&change.prefab, &change.new_file)?);
        }
        Ok(moved)
    }

    /// Takes the new content of a prefab over into its live instances. Returns the entities of the scene that hung under
    /// a part the prefab no longer has.
    pub fn reload_prefab(&mut self, path: &PrefabPath, root: &Json) -> Result<Vec<Uuid>> {
        self.scene.in_files = None;
        let lifted = self.with_whole_level(|runtime| runtime.world.reload_prefab(path, root))?;
        let mut moved = Vec::new();
        for entity in lifted {
            record_place(&self.world, entity, &mut self.scene.edits);
            let uuid = self.world.entities().expect_uuid(entity);
            warn!(
                "Entity {uuid} hung under a part that prefab '{}' no longer has, so it is under the part above now",
                path.as_str()
            );
            moved.push(uuid);
        }
        Ok(moved)
    }

    pub(super) fn refresh_prefab(&mut self, path: &str, root: &Json) -> Result<()> {
        if self.world.prefabs.contains(path) {
            self.reload_prefab(&PrefabPath::from_text(path), root)?;
        }
        Ok(())
    }

    pub(super) fn reload_prefab_under_edits(&mut self, path: &str, root: &Json) -> Result<()> {
        self.refresh_prefab(path, root)?;
        self.scene.edits.note_files_written();
        let mut edits = self.scene.edits.clone();
        let of_instances = take_instance_edits(&self.world, &*self.files, &mut edits);
        self.reapply_instance_edits(&of_instances)
    }

    /// The reload of a prefab file wrote over the edits of its instances that are still unsaved.
    fn reapply_instance_edits(&mut self, edits: &SceneEditSet) -> Result<()> {
        let mut kept = SceneEditSet::default();
        for (uuid, edits) in edits.iter() {
            if self.world.entities().find_by_uuid(uuid).is_some() {
                kept.set(uuid, edits.clone());
            } else {
                warn!(
                    "The unsaved changes of entity {uuid} are gone: the prefab saved now has no such entity"
                );
                self.scene.edits.discard_entity_edits(uuid);
            }
        }
        apply_instance_edits(&mut self.world, &kept)?;
        self.world.sync_transforms();
        Ok(())
    }

    /// With the unsaved edits on the old and the new file, the world keeps showing them and a save writes what is on
    /// the screen.
    pub(super) fn reload_open_scene(&mut self) -> Result<()> {
        self.with_whole_level(Self::reload_whole_open_scene)
    }

    fn reload_whole_open_scene(&mut self) -> Result<()> {
        let path = self.scene.path_or_empty().to_owned();
        let text = self.read_scene_text(&path)?;
        let file = self.scene_file(Some(path.clone()), text.clone())?;
        self.check_prefab_file(&path, &file.root)?;
        let last_read = self.scene_as_last_read();
        if let Err(error) = &last_read {
            info!("'{path}' is read as a whole: {}", error.message);
        }
        let old_root = last_read.as_ref().ok().map(|file| file.root.clone());
        let new_root = file.root.clone();
        let edits = &self.scene.edits;
        let previous = last_read.ok().map(|file| self.put_edits(file, edits));
        let next = self.put_edits(file, edits);
        let previous = previous.as_ref().map(|previous| &previous.scene);
        for moved in hot_reload_scene(&mut self.world, &next.scene, previous)? {
            teleport_to_edited_transform(&mut self.world, moved);
        }
        if let Some(old_root) = old_root {
            warn_about_hidden_changes(&old_root, &new_root, &self.scene.edits);
        }
        self.reapply_instance_edits(&next.instance_edits)?;
        let text = SceneText::from(text);
        if !std::mem::replace(&mut self.scene.text, text.clone()).is_same(&text) {
            self.scene.edits.note_files_written();
        }
        self.warn_about_missing_game();
        Ok(())
    }

    /// The root of the prefab that is open by itself.
    pub fn find_open_prefab_root(&self) -> Option<EntityId> {
        if !is_prefab_file(self.scene.path_or_empty()) {
            return None;
        }
        find_authored_root(&self.world)
    }

    /// A prefab or an effect is open by itself, so the entities spawned at runtime are only its stage.
    pub fn is_preview_stage_shown(&self) -> bool {
        self.find_open_prefab_root().is_some() || self.find_open_effect().is_some()
    }
}
