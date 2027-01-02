use std::collections::BTreeMap;

use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_runtime::runtime::Runtime;
use plana_world::components::{Name, RuntimeSpawned};
use plana_world::entity::EntityId;
use plana_world::prefab::authoring::{is_instance_part, record_despawned_with};
use plana_world::world::World;

use super::prefab_files::PrefabFileEdit;
use super::step::{
    ComponentBefore, Done, EntityBefore, PresentComponent, RemovedEntity, UndoResult, UndoStep,
};

fn one_component(name: &str, fields: Json) -> Json {
    let mut components = Json::object();
    components.set(name, fields);
    components
}

/// The fields that `fields` names, with their values in `now`; null for one that is not there.
fn select_fields(now: &Json, fields: &Json) -> Json {
    let mut selected = Json::object();
    for field in fields.members().keys() {
        selected.set(field, now[field].clone());
    }
    selected
}

fn is_gone(uuid: Uuid) -> String {
    format!("Entity {uuid} is gone (the game removed it), so its changes stay undone")
}

/// Whether every step after this one is taken back already.
#[derive(Clone, Copy, PartialEq, Eq)]
pub(super) enum Position {
    Newest,
    BelowOthers,
}

impl UndoStep {
    /// Takes the step back and returns the step that makes it again.
    pub(super) fn restore(
        &self,
        runtime: &mut Runtime,
        result: &mut UndoResult,
        position: Position,
    ) -> Self {
        runtime.with_whole_level(|runtime| self.restore_in_whole_level(runtime, result, position))
    }

    fn restore_in_whole_level(
        &self,
        runtime: &mut Runtime,
        result: &mut UndoResult,
        position: Position,
    ) -> Self {
        let mut inverse = self.make_inverse(runtime);
        // Which entities are parts of a prefab instance, and so not of the scene file, is known only from the loaded
        // prefab. So the files that come back are there before the entities, and those that go away stay until after.
        self.restore_prefab_files(runtime, |edit| !edit.is_new_file(), &mut inverse, result);
        if position == Position::Newest && self.is_scene_loaded_again(runtime) {
            self.go_back_by_edits(runtime, result);
        } else {
            self.restore_entities(runtime, result);
            self.record_restored_as_edits(runtime);
        }
        self.forget_unchanged(runtime);
        self.restore_prefab_files(runtime, PrefabFileEdit::is_new_file, &mut inverse, result);
        self.restore_values(runtime, result);
        self.restore_effects(runtime, &mut inverse, result);
        let entities = runtime.world.entities();
        let removed = self.entities.iter().filter(|before| before.is_removed());
        let revived = removed.filter(|before| entities.find_by_uuid(before.uuid).is_some());
        result.revived.extend(revived.map(|before| before.uuid));
        inverse
    }

    fn make_inverse(&self, runtime: &mut Runtime) -> Self {
        let mut inverse = Self::new(self.source.clone(), self.group, runtime);
        for &uuid in self.scene_edits.keys() {
            inverse.record_scene_edits(runtime, uuid);
        }
        for before in &self.entities {
            inverse.record_present_of(runtime, before);
            let recorded = inverse
                .entities
                .iter_mut()
                .find(|other| other.uuid == before.uuid);
            if let Some(now) = recorded {
                now.prefab_local_uuid = now.prefab_local_uuid.or(before.prefab_local_uuid);
            }
        }
        for (tuning, fields) in &self.tunings {
            let now = runtime.world.tuning_to_json(tuning, FieldFilter::Editable);
            let selected = select_fields(&now, fields);
            inverse.tunings.insert(tuning.clone(), selected);
        }
        for (path, fields) in &self.looks {
            let now = runtime.material_look(path).unwrap_or_default();
            inverse
                .looks
                .insert(path.clone(), select_fields(&now, fields));
        }
        for path in self.prefab_files.keys() {
            inverse.record_prefab_file_write(runtime.files(), path);
        }
        inverse
    }

    /// Records the present state of what restoring `before` would change.
    fn record_present_of(&mut self, runtime: &mut Runtime, before: &EntityBefore) {
        let Some(entity) = runtime.world.entities().find_by_uuid(before.uuid) else {
            if let Done::Removed(removed) = &before.done {
                self.record_spawned(runtime, before.uuid, removed.at_runtime);
            }
            return;
        };
        if !matches!(before.done, Done::Edited) {
            for member in runtime.world.with_descendants(&[entity]) {
                self.record_despawned(runtime, member);
            }
            return;
        }
        for (component, values) in &before.components {
            match values {
                ComponentBefore::Present(present) if present.removed.is_none() => {
                    let fields: Vec<_> =
                        present.fields.members().keys().map(|key| &**key).collect();
                    self.record_fields(runtime, entity, component, &fields);
                }
                _ => self.record_component_removed(runtime, entity, component),
            }
        }
        if before.name.is_some() {
            self.record_name(runtime, entity);
        }
    }

    fn restore_prefab_files(
        &self,
        runtime: &mut Runtime,
        is_picked: impl Fn(&PrefabFileEdit) -> bool,
        inverse: &mut Self,
        result: &mut UndoResult,
    ) {
        let saved_since = self.file_revision != runtime.scene_edits().file_revision();
        for (path, edit) in &self.prefab_files {
            if !is_picked(edit) {
                continue;
            }
            match edit.restore(runtime, path, saved_since) {
                Ok(()) => result.prefab_files_restored += 1,
                Err(error) => {
                    let problem = format!("Prefab file '{path}': {error}");
                    result.problems.push(problem);
                }
            }
            inverse.note_prefab_file_written(runtime.files(), path);
        }
    }

    /// The scene was loaded again since (Play, Stop, a rewind), so what the entities were like then is no guide: the
    /// scene goes back to the edits it had.
    fn is_scene_loaded_again(&self, runtime: &Runtime) -> bool {
        !self.entities.is_empty()
            && self.scene_generation != runtime.scene_generation()
            && self.file_revision == runtime.scene_edits().file_revision()
    }

    fn go_back_by_edits(&self, runtime: &mut Runtime, result: &mut UndoResult) {
        let mut earlier = runtime.scene_edits().clone();
        earlier.go_back_to(&self.scene_edits);
        if let Err(error) = runtime.change_scene_edits_to(earlier) {
            result.problems.push(format!("The scene: {error}"));
            return;
        }
        let entities = runtime.world.entities();
        for before in &self.entities {
            if matches!(before.done, Done::Spawned { .. }) {
                result.entities_removed += 1;
            } else if entities.find_by_uuid(before.uuid).is_some() {
                result.entities_restored += 1;
            } else {
                result.problems.push(is_gone(before.uuid));
            }
        }
    }

    /// What the step spawned goes last: by then every entity that was there before hangs under its old parent again.
    fn restore_entities(&self, runtime: &mut Runtime, result: &mut UndoResult) {
        let find = |runtime: &Runtime, before: &EntityBefore| {
            runtime.world.entities().find_by_uuid(before.uuid)
        };
        for before in &self.entities {
            let is_of_scene = matches!(before.done, Done::Spawned { at_runtime: false });
            if is_of_scene && find(runtime, before).is_none() {
                let (_, edits) = runtime.world_and_edits();
                edits.record_despawned_uuid(before.uuid, "");
            }
        }
        for before in self.entities.iter().filter(|before| before.is_removed()) {
            if let Some(replacement) = find(runtime, before) {
                self.remove_with_descendants(runtime, replacement, result);
            }
        }
        let gone = self
            .entities
            .iter()
            .filter_map(|before| match &before.done {
                Done::Removed(removed) => Some((before.uuid, &**removed)),
                _ => None,
            });
        let mut gone: Vec<_> = gone.collect();
        gone.sort_by_key(|(_, removed)| removed.slot);
        for (uuid, removed) in gone {
            spawn_again(&mut runtime.world, uuid, removed, result);
        }
        for before in self.entities.iter().rev() {
            if !matches!(before.done, Done::Spawned { .. }) {
                before.restore(runtime, result);
            }
        }
        for before in self.entities.iter().rev() {
            if matches!(before.done, Done::Spawned { .. })
                && let Some(entity) = find(runtime, before)
            {
                self.remove_with_descendants(runtime, entity, result);
                result.entities_removed += 1;
            }
        }
        runtime.world.sync_transforms();
    }

    /// A despawn takes the children along, also those put under the entity after the step.
    fn remove_with_descendants(
        &self,
        runtime: &mut Runtime,
        root: EntityId,
        result: &mut UndoResult,
    ) {
        let (world, edits) = runtime.world_and_edits();
        let members = world.with_descendants(&[root]);
        for &member in &members {
            let uuid = world.entities().expect_uuid(member);
            let is_of_step = self.find_entity(uuid).is_some();
            if !is_of_step && is_instance_part(world, member) {
                continue;
            }
            record_despawned_with(edits, world, member, &members);
            if !is_of_step {
                result.problems.push(format!(
                    "Entity '{}' ({uuid}) was put under a removed entity later, so it is gone as well",
                    world.name_of(member)
                ));
            }
        }
        world.despawn(root);
    }

    /// Writes down that the scene differs from its file as it did before the step.
    fn record_restored_as_edits(&self, runtime: &mut Runtime) {
        let (world, edits) = runtime.world_and_edits();
        let is_file_unchanged = self.file_revision == edits.file_revision();
        for before in &self.entities {
            let Some(entity) = world.entities().find_by_uuid(before.uuid) else {
                continue;
            };
            if before.is_removed() {
                let now = edits.find(before.uuid);
                let is_removal_unsaved = is_file_unchanged
                    || now.is_some_and(plana_world::scene::edits::EntityEdits::is_despawned);
                // The scene file never lists the parts of a prefab instance, so none of them is a new entity of the
                // scene.
                if is_removal_unsaved || is_instance_part(world, entity) {
                    edits.set(before.uuid, self.scene_edits[&before.uuid].clone());
                } else {
                    edits.record_spawn(world, entity, before.prefab_local_uuid);
                }
                continue;
            }
            for (component, values) in &before.components {
                let ComponentBefore::Present(present) = values else {
                    edits.record_component_removed(world, entity, component);
                    continue;
                };
                let removed = present
                    .removed
                    .iter()
                    .flat_map(plana_core::json::Json::members);
                let fields = present.fields.members().iter().chain(removed);
                let fields: Vec<_> = fields.map(|(field, _)| &**field).collect();
                edits.record_fields(world, entity, component, &fields);
                if !present.scene_fields.is_empty() {
                    let in_scene = one_component(component, present.scene_fields.clone());
                    edits.replace_recorded_fields(before.uuid, &in_scene);
                }
                if component == "Transform"
                    && let Some(placement) = before.placement
                {
                    edits.restore_inheritance(before.uuid, placement, &fields);
                }
            }
            if before.name.is_some() {
                edits.record_name(world, entity);
            }
        }
    }

    fn restore_values(&self, runtime: &mut Runtime, result: &mut UndoResult) {
        for (tuning, fields) in &self.tunings {
            match runtime.restore_tuning_fields(tuning, fields) {
                Ok(()) => {
                    let names = fields.members().keys();
                    let names = names.map(|field| format!("{tuning}.{field}"));
                    result.tuning_fields_restored.extend(names);
                }
                Err(error) => result.problems.push(format!("Tuning '{tuning}': {error}")),
            }
        }
        for (path, fields) in &self.looks {
            match runtime.change_material_look(path, fields) {
                Ok(()) => result.are_materials_restored = true,
                Err(error) => result.problems.push(format!("Material: {error}")),
            }
        }
    }

    fn restore_effects(&self, runtime: &mut Runtime, inverse: &mut Self, result: &mut UndoResult) {
        for (path, edit) in &self.effects {
            let mut revert = || {
                let before = runtime.read_effect(path)?.root;
                runtime.revert_effect_edit(path, &edit.before, &edit.after)?;
                let now = runtime.read_effect(path)?.root;
                inverse.record_effect_change(path, before, now);
                Ok::<_, Error>(())
            };
            match revert() {
                Ok(()) => result.effects_restored.push(path.clone()),
                Err(error) => {
                    let problem = format!("Particle effect '{path}': {error}");
                    result.problems.push(problem);
                }
            }
        }
    }

    /// The scene's edits as they were, once the step is taken back in the same file.
    pub(super) fn restore_scene_edits(&self, runtime: &mut Runtime) {
        let earlier: &BTreeMap<_, _> = &self.scene_edits;
        let (_, edits) = runtime.world_and_edits();
        if !earlier.is_empty() && self.file_revision == edits.file_revision() {
            edits.go_back_to(earlier);
        }
    }
}

fn spawn_again(world: &mut World, uuid: Uuid, removed: &RemovedEntity, result: &mut UndoResult) {
    let name = removed.whole.str_or("name", "");
    let Some(entity) = world.spawn_with_uuid(name, uuid) else {
        result.problems.push(format!(
            "Entity {uuid} cannot come back: another entity has its uuid now"
        ));
        return;
    };
    if removed.at_runtime {
        world.insert(entity, RuntimeSpawned::default());
    }
    let components = &removed.whole["components"];
    if let Err(error) = world.patch_components_json(entity, components, FieldFilter::All) {
        let problem = format!("Entity {name} came back incomplete: {error}");
        result.problems.push(problem);
    }
}

impl EntityBefore {
    fn is_removed(&self) -> bool {
        matches!(self.done, Done::Removed(_))
    }

    fn restore(&self, runtime: &mut Runtime, result: &mut UndoResult) {
        let Some(entity) = runtime.world.entities().find_by_uuid(self.uuid) else {
            if !self.is_removed() {
                result.problems.push(is_gone(self.uuid));
            }
            return;
        };
        for (component, before) in &self.components {
            if let Err(problem) = before.restore(runtime, entity, component) {
                let problem = format!("{component} of entity {}: {problem}", self.uuid);
                result.problems.push(problem);
            }
        }
        if let Some(previous) = self.placement
            && let Some(prefab) = runtime.world.get_mut::<plana_world::prefab::Prefab>(entity)
        {
            let all = self.is_removed() || self.components.contains_key("Prefab");
            let restores = |key: &str| {
                all || matches!(self.components.get("Transform"),
                Some(ComponentBefore::Present(value)) if value.removed.is_some() || value.fields.contains(key))
            };
            if restores("rotation") {
                prefab.placement.rotation = previous.rotation;
            }
            if restores("scale") {
                prefab.placement.scale = previous.scale;
            }
        }
        if let Some(name) = &self.name {
            runtime.world.insert(entity, Name { name: name.clone() });
        }
        result.entities_restored += 1;
    }
}

impl ComponentBefore {
    fn restore(&self, runtime: &mut Runtime, entity: EntityId, component: &str) -> Result<()> {
        let Some(pool) = runtime.world.pool_by_name(component) else {
            return Ok(());
        };
        let is_there = pool.contains(entity);
        match self {
            Self::Missing if is_there => runtime
                .world
                .remove_components_by_name(entity, &[component.to_owned()]),
            Self::Missing => Ok(()),
            Self::Present(present) => {
                if !is_there && present.removed.is_none() {
                    return Err(Error::invalid("it is gone"));
                }
                let patch = present.patch();
                if patch.is_empty() && is_there {
                    return Ok(());
                }
                let components = one_component(component, patch);
                runtime.edit_components(entity, &components, FieldFilter::All)
            }
        }
    }
}

impl PresentComponent {
    /// All of a removed component with its fields as they were before; else only these.
    fn patch(&self) -> Json {
        let mut patch = self.removed.clone().unwrap_or_else(Json::object);
        for (field, value) in self.fields.members() {
            patch.set(field, value.clone());
        }
        patch
    }
}
