use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_world::components::{ChildOf, Name};
use plana_world::entity::EntityId;
use plana_world::prefab::authoring::find_instance_of;
use plana_world::prefab::{PendingSpawn, Prefab, SpawnOptions};
use plana_world::scene::edits::EntityEdits;
use plana_world::world::World;

use super::{WorldEditor, field_names, find_entity};

/// What to do to go back to the scene file, by entity.
#[derive(Default)]
struct WayBack {
    /// They are not in the file.
    remove: Vec<Uuid>,
    /// They are in the file, but not in the scene as the file's.
    bring_back: Vec<Uuid>,
    reset_fields: Vec<Uuid>,
}

impl WorldEditor<'_> {
    /// Puts the picked entities back as the scene file has them and forgets their unsaved edits, with those of the
    /// entities they need: what was deleted with them or is under a new one. Returns every entity put back.
    pub fn discard(&mut self, picked: &[Uuid]) -> Result<Vec<Uuid>> {
        let mut saved = self.runtime.read_saved_scene()?;
        let discarded = self.list_discarded_with(&saved, picked);
        self.place_new_instances(&mut saved, &discarded)?;
        let way_back = self.plan_way_back(&saved, &discarded)?;

        for &uuid in &way_back.reset_fields {
            self.reset_fields(&saved, uuid).context(uuid)?;
        }
        let step = self.undo.open_step(self.source, self.runtime);
        for &uuid in &way_back.remove {
            // Its parent may have taken it along.
            let Some(entity) = self.runtime.world.entities().find_by_uuid(uuid) else {
                continue;
            };
            for member in self.runtime.world.with_descendants(&[entity]) {
                step.record_despawned(self.runtime, member);
            }
            self.runtime.world.despawn(entity);
        }
        for &uuid in &way_back.bring_back {
            let whole = saved.entity_to_json(find_entity(&saved, uuid)?, FieldFilter::Saved);
            let world = &mut self.runtime.world;
            let name = whole.str_or("name", "");
            let entity = world.spawn_with_uuid(name, uuid).ok_or_else(|| {
                let message = format!("another entity has the uuid {uuid} now");
                Error::refused(message)
            })?;
            step.record_spawned(self.runtime, uuid, false);
            let components = &whole["components"];
            let world = &mut self.runtime.world;
            world
                .patch_components_json(entity, components, FieldFilter::All)
                .context(uuid)?;
        }
        for &uuid in &discarded {
            let world = &mut self.runtime.world;
            if let Some(original) = saved
                .entities()
                .find_by_uuid(uuid)
                .and_then(|id| saved.get::<Prefab>(id))
                && let Some(entity) = world.entities().find_by_uuid(uuid)
                && let Some(prefab) = world.get_mut::<Prefab>(entity)
            {
                prefab.placement = original.placement;
            }
            step.record_scene_edits(self.runtime, uuid);
            self.runtime.world_and_edits().1.discard_entity_edits(uuid);
        }
        self.runtime.world.sync_transforms();
        Ok(discarded)
    }

    fn list_discarded_with(&self, saved: &World, picked: &[Uuid]) -> Vec<Uuid> {
        let (world, edits) = (self.world(), self.scene_edits());
        let mut discarded: Vec<Uuid> = Vec::new();
        let add = |discarded: &mut Vec<Uuid>, uuid| {
            if edits.find(uuid).is_some() && !discarded.contains(&uuid) {
                discarded.push(uuid);
            }
        };
        let add_if_despawned = |discarded: &mut Vec<Uuid>, uuid| {
            if edits.find(uuid).is_some_and(EntityEdits::is_despawned) {
                add(discarded, uuid);
            }
        };
        for &uuid in picked {
            add(&mut discarded, uuid);
        }
        let mut visited = 0;
        while let Some(&uuid) = discarded.get(visited) {
            visited += 1;
            let Some(edited) = edits.find(uuid) else {
                continue;
            };
            let entity = world.entities().find_by_uuid(uuid);
            if let Some(entity) = entity.filter(|_| edited.is_spawned()) {
                for member in world.with_descendants(&[entity]) {
                    let member = world.entities().expect_uuid(member);
                    add(&mut discarded, member);
                }
                for part in world.prefab_instance_members(entity) {
                    add_if_despawned(&mut discarded, part);
                }
            }
            let Some(in_file) = saved.entities().find_by_uuid(uuid) else {
                continue;
            };
            let child_of = saved.get::<ChildOf>(in_file);
            if let Some(parent) = child_of.and_then(|child_of| child_of.parent) {
                add_if_despawned(&mut discarded, parent.id);
            }
            if edited.is_despawned() || edited.replaces_file_entry {
                for member in saved.with_descendants(&[in_file]) {
                    let member = saved.entities().expect_uuid(member);
                    add_if_despawned(&mut discarded, member);
                }
            }
        }
        discarded
    }

    /// The parts of an instance that no file has yet go back to what its prefab gives.
    fn place_new_instances(&self, saved: &mut World, discarded: &[Uuid]) -> Result<()> {
        let world = self.world();
        for (root, instance) in &world.query::<(EntityId, &Prefab)>() {
            let uuid = world.entities().expect_uuid(root);
            let is_spawned = self.scene_edits().find(uuid);
            let is_new = is_spawned.is_some_and(EntityEdits::is_spawned)
                && saved.entities().find_by_uuid(uuid).is_none();
            if is_new && !discarded.contains(&uuid) {
                saved.spawn_prefab_now(PendingSpawn {
                    prefab: instance.path.clone(),
                    root: uuid,
                    options: SpawnOptions::default(),
                })?;
            }
        }
        Ok(())
    }

    fn plan_way_back(&self, saved: &World, discarded: &[Uuid]) -> Result<WayBack> {
        let (world, edits) = (self.world(), self.scene_edits());
        let mut way_back = WayBack::default();
        for &uuid in discarded {
            let Some(edited) = edits.find(uuid) else {
                continue;
            };
            let entity = world.entities().find_by_uuid(uuid);
            if let Some(entity) = entity {
                self.check_not_dragged(entity)?;
            }
            let is_in_file = saved.entities().find_by_uuid(uuid).is_some();
            if is_in_file && (edited.is_despawned() || edited.replaces_file_entry) {
                way_back.bring_back.push(uuid);
            }
            let Some(entity) = entity else {
                continue;
            };
            if edited.is_spawned() {
                way_back.remove.push(uuid);
            }
            if edited.is_spawned() || edited.is_despawned() {
                continue;
            }
            if is_in_file {
                way_back.reset_fields.push(uuid);
            } else if !self.leaves_with_instance(entity, discarded) {
                return Err(Error::not_found(format!(
                    "the scene file has no entity {uuid} to go back to; scene_reload loads it again"
                )));
            }
        }
        Ok(way_back)
    }

    fn leaves_with_instance(&self, part: EntityId, discarded: &[Uuid]) -> bool {
        let root = find_instance_of(self.world(), part)
            .and_then(|instance| self.world().entities().uuid(instance.root));
        root.is_some_and(|root| {
            discarded.contains(&root)
                && self
                    .scene_edits()
                    .find(root)
                    .is_some_and(EntityEdits::is_spawned)
        })
    }

    fn reset_fields(&mut self, saved: &World, uuid: Uuid) -> Result<()> {
        let edits = self.scene_edits().find(uuid).cloned().unwrap_or_default();
        let entity = find_entity(self.world(), uuid)?;
        let whole = saved.entity_to_json(find_entity(saved, uuid)?, FieldFilter::Saved);
        let in_file = &whole["components"];
        let mut restored = Json::object();
        let mut added = Vec::new();
        let step = self.undo.open_step(self.source, self.runtime);
        for (component, fields) in &edits.changed_fields {
            let Some(saved_fields) = in_file.get(component) else {
                step.record_component_removed(self.runtime, entity, component);
                added.push(component.clone());
                continue;
            };
            step.record_fields(self.runtime, entity, component, &field_names(fields));
            for field in fields.members().keys() {
                if let Some(value) = saved_fields.get(field) {
                    restored.entry_object(component).set(field, value.clone());
                }
            }
        }
        for component in &edits.removed_components {
            if let Some(fields) = in_file.get(component) {
                step.record_fields(self.runtime, entity, component, &field_names(fields));
                restored.set(component, fields.clone());
            }
        }
        if edits.new_name().is_some() {
            step.record_name(self.runtime, entity);
            let name = whole.str_or("name", "").to_owned();
            self.runtime.world.insert(entity, Name { name });
        }
        self.runtime
            .edit_components(entity, &restored, FieldFilter::All)?;
        self.runtime.world.remove_components_by_name(entity, &added)
    }
}
