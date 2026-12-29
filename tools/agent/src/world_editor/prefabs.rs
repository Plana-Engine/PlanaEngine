use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use plana_core::asset_path::PrefabPath;
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_world::entity::EntityId;
use plana_world::prefab::authoring::{
    build_prefab_from_entities, find_moved_links, make_local_uuid,
};
use plana_world::prefab::variant::make_empty_variant;
use plana_world::prefab::{PendingSpawn, Prefab, PrefabTemplate};
use plana_world::scene::to_file_form;

use super::{WorldEditor, field_names, find_entity, options_like};
use crate::undo::list_missing_folders;

impl WorldEditor<'_> {
    fn check_not_playing(&self, what_would_keep: &str) -> Result<()> {
        if !self.runtime.has_play_started() {
            return Ok(());
        }
        Err(Error::refused(format!(
            "the game is playing, so {what_would_keep} would keep what the game changed; stop it (sim_stop) first"
        )))
    }

    /// Where a prefab file goes on the disk that does not exist yet.
    fn find_new_prefab_file(&self, path: &PrefabPath) -> Result<PathBuf> {
        let path = path.as_str();
        let file = self.runtime.files().resolve_mounted_write_path(path);
        let file = file.ok_or_else(|| {
            Error::refused(format!("'{path}' is not inside a writable VFS mount"))
        })?;
        if file.exists() {
            return Err(Error::refused(format!(
                "'{path}' already exists; pick another name, or open the existing prefab to edit it"
            )));
        }
        Ok(file)
    }

    /// Returns the prefab as it reads back from the new file.
    fn write_new_prefab_file(
        &mut self,
        path: &PrefabPath,
        file: &Path,
        content: &Json,
    ) -> Result<Rc<PrefabTemplate>> {
        let new_folders = list_missing_folders(file);
        let bytes = content.to_canonical_text().into_bytes();
        self.runtime
            .files()
            .write_bytes(path.as_str(), &bytes)
            .context("prefab")?;
        // A deleted prefab of the same name may still be read.
        self.runtime.world.prefabs.forget(path);
        let read_back = self.runtime.world.load_prefab(path).map_err(|error| {
            // The failure that matters is the one to read it.
            let _ = fs::remove_file(file);
            error.context("the new prefab does not read back, so nothing changed")
        })?;
        self.undo
            .open_step(self.source, self.runtime)
            .record_new_prefab_file(self.runtime.files(), path.as_str(), new_folders);
        Ok(read_back)
    }

    pub fn create_prefab_variant(&mut self, base: &PrefabPath, path: &PrefabPath) -> Result<()> {
        PrefabTemplate::read_file(self.world(), self.runtime.files(), base)?;
        let file = self.find_new_prefab_file(path)?;
        self.write_new_prefab_file(path, &file, &make_empty_variant(base))?;
        Ok(())
    }

    /// Writes the entity and everything under it into a new prefab file and puts an instance in their place.
    pub fn save_as_prefab(&mut self, root: EntityId, path: &PrefabPath) -> Result<EntityId> {
        if self.runtime.find_open_prefab_root().is_some() {
            return Err(Error::refused(
                "a prefab cannot hold another prefab, and a prefab is open; scene_save with another path saves a copy \
                 of it",
            ));
        }
        self.check_not_playing("the prefab")?;
        let selection = self.world().with_descendants(&[root]);
        for &entity in &selection {
            self.check_not_dragged(entity)?;
        }
        let file = self.find_new_prefab_file(path)?;
        let world = self.world();
        let uuid_of = |entity| world.entities().expect_uuid(entity);
        let root_uuid = uuid_of(root);
        let selected: Vec<_> = selection.iter().map(|&entity| uuid_of(entity)).collect();
        let spawn = PendingSpawn {
            prefab: path.clone(),
            root: root_uuid,
            options: options_like(world, root),
        };
        let mut content = build_prefab_from_entities(world, root)?;
        to_file_form(world, &mut content, "");
        let template = self.write_new_prefab_file(path, &file, &content)?;

        let in_instance = |uuid| template.instance_uuid(root_uuid, make_local_uuid(uuid));
        let moved: BTreeMap<_, _> = selected
            .iter()
            .map(|&uuid| (uuid, in_instance(uuid)))
            .collect();
        self.record_despawned(&selection);
        let links_into_it = find_moved_links(self.world(), &moved);
        let world = &mut self.runtime.world;
        world.despawn(root);
        world.spawn_prefab_now(spawn).map_err(|error| {
            let message = format!(
                "'{}' was written but the instance could not replace the selection (undo to get it back): {error}",
                path.as_str()
            );
            Error::new(error.code, message)
        })?;
        for (entity, components) in links_into_it {
            let step = self.undo.open_step(self.source, self.runtime);
            for (component, fields) in components.members() {
                step.record_fields(self.runtime, entity, component, &field_names(fields));
            }
            self.apply_fields(entity, &components)?;
        }
        let instance = find_entity(self.world(), root_uuid)?;
        self.runtime.world.sync_transforms();
        let (world, edits) = self.runtime.world_and_edits();
        edits.record_spawn(world, instance, None);
        Ok(instance)
    }

    /// The instance's entities stay as they are, as the scene's own; the prefab no longer changes them.
    pub fn unpack_prefab(&mut self, root: EntityId) -> Result<()> {
        if !self.world().has::<Prefab>(root) {
            bail!("only the top entity of a prefab instance can be unpacked");
        }
        if self.runtime.find_open_prefab_root() == Some(root) {
            return Err(Error::refused(
                "this is the prefab itself, which is open here",
            ));
        }
        self.check_not_playing("the entities")?;
        let entities = self.world().entities();
        let root_uuid = entities.expect_uuid(root);
        let parts = self.world().prefab_instance_members(root);
        for part in parts.iter().chain([&root_uuid]) {
            if let Some(part) = entities.find_by_uuid(*part) {
                self.check_not_dragged(part)?;
            }
        }
        let step = self.undo.open_step(self.source, self.runtime);
        step.record_component_removed(self.runtime, root, "Prefab");
        for &uuid in parts.iter().chain([&root_uuid]) {
            step.record_scene_edits(self.runtime, uuid);
        }
        let (world, edits) = self.runtime.world_and_edits();
        world.remove::<Prefab>(root);
        // The file's entry of the instance gives way to one that holds every value.
        edits.record_despawned(world, root);
        edits.record_spawn(world, root, None);
        for part in parts {
            edits.discard_entity_edits(part);
            if let Some(part) = world.entities().find_by_uuid(part) {
                edits.record_spawn(world, part, None);
            }
        }
        Ok(())
    }
}
