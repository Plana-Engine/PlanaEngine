use std::collections::{BTreeMap, BTreeSet};
use std::path::PathBuf;

use plana_core::json::Json;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_platform::file_system::FileSystem;
use plana_runtime::runtime::Runtime;
use plana_world::entity::EntityId;
use plana_world::prefab::authoring::find_instance_of;
use plana_world::prefab::{PlacementOverrides, Prefab};
use plana_world::scene::edits::EntityEdits;
use plana_world::world::World;

use super::prefab_files::PrefabFileEdit;
use crate::EditSource;

/// Everything one group of edits changed, as it was before.
#[derive(Clone)]
pub struct UndoStep {
    pub(super) source: EditSource,
    pub(super) group: u64,
    /// `Runtime::scene_generation` when the step began.
    pub(super) scene_generation: u64,
    /// `SceneEditSet::opening` when the step began.
    opening: u64,
    /// `SceneEditSet::file_revision` when the step began.
    pub(super) file_revision: u64,
    /// In the order in which the step changed them.
    pub(super) entities: Vec<EntityBefore>,
    /// Of the entities the step changed; empty edits for one that had none.
    pub(super) scene_edits: BTreeMap<Uuid, EntityEdits>,
    /// By tuning. A field that is null was not there.
    pub(super) tunings: BTreeMap<String, Json>,
    /// By material path. A field that is null was not there.
    pub(super) looks: BTreeMap<String, Json>,
    pub(super) effects: BTreeMap<String, EffectEdit>,
    pub(super) prefab_files: BTreeMap<String, PrefabFileEdit>,
}

#[derive(Clone)]
pub(super) struct EntityBefore {
    pub uuid: Uuid,
    pub done: Done,
    pub placement: Option<PlacementOverrides>,
    /// Of a part of a prefab instance that the step spawned or removed.
    pub prefab_local_uuid: Option<Uuid>,
    pub name: Option<String>,
    pub components: BTreeMap<String, ComponentBefore>,
}

/// What a step did to an entity.
#[derive(Clone)]
pub(super) enum Done {
    Edited,
    Spawned { at_runtime: bool },
    Removed(Box<RemovedEntity>),
}

#[derive(Clone)]
pub(super) struct RemovedEntity {
    pub whole: Json,
    /// Entities come back in this order, which is the one the Outliner shows.
    pub slot: u32,
    pub at_runtime: bool,
}

#[derive(Clone)]
pub(super) enum ComponentBefore {
    /// The step added it.
    Missing,
    Present(PresentComponent),
}

#[derive(Clone)]
pub(super) struct PresentComponent {
    /// Only what the step changed.
    pub fields: Json,
    /// What the scene kept in the fields that play had moved on from it.
    pub scene_fields: Json,
    /// All of it, once the step removed it.
    pub removed: Option<Json>,
}

#[derive(Clone)]
pub(super) struct EffectEdit {
    pub before: Json,
    pub after: Json,
}

/// How much a step changed.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct UndoSummary {
    pub entities: usize,
    pub tunings: usize,
    pub materials: usize,
    pub particle_effects: usize,
    pub prefab_files: usize,
    /// Another scene is open now, so its entities and prefab files cannot go back.
    pub is_of_replaced_scene: bool,
}

/// One value a step changed, for people to read.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UndoChange {
    pub target: String,
    pub what: String,
    pub before: String,
    pub now: String,
}

/// What taking a step back did.
#[derive(Clone, Debug, Default)]
pub struct UndoResult {
    pub entities_restored: usize,
    pub entities_removed: usize,
    /// "render.Exposure"
    pub tuning_fields_restored: Vec<String>,
    pub are_materials_restored: bool,
    pub effects_restored: Vec<String>,
    pub prefab_files_restored: usize,
    pub revived: Vec<Uuid>,
    pub problems: Vec<String>,
}

impl UndoResult {
    pub(super) fn of_problem(problem: &str) -> Self {
        Self {
            problems: vec![problem.to_owned()],
            ..Self::default()
        }
    }

    pub fn describe(&self) -> String {
        let mut done = Vec::new();
        if self.entities_restored > 0 {
            done.push(format!("{} entities put back", self.entities_restored));
        }
        if self.entities_removed > 0 {
            done.push(format!(
                "{} spawned entities removed",
                self.entities_removed
            ));
        }
        let tunings = self.tuning_fields_restored.iter();
        done.extend(tunings.map(|field| format!("tuning '{field}' restored")));
        if self.are_materials_restored {
            done.push("material looks restored".to_owned());
        }
        let effects = self.effects_restored.iter();
        done.extend(effects.map(|path| format!("particle effect '{path}' restored")));
        if self.prefab_files_restored > 0 {
            done.push(format!(
                "{} prefab files restored",
                self.prefab_files_restored
            ));
        }
        if done.is_empty() {
            return "nothing left to change".to_owned();
        }
        done.join("; ")
    }
}

fn read_component(world: &World, entity: EntityId, component: &str) -> Option<Json> {
    let pool = world.pool_by_name(component)?;
    pool.read_json(entity, FieldFilter::Editable)
}

/// What a save would write for the component; nothing for one the scene does not have.
fn read_scene_fields(
    saved: Option<&World>,
    uuid: Uuid,
    component: &str,
    edits: &EntityEdits,
) -> Json {
    if edits.is_spawned() || edits.removed_components.contains(component) {
        return Json::object();
    }
    let in_file = saved.and_then(|saved| {
        let entity = saved.entities().find_by_uuid(uuid)?;
        saved
            .pool_by_name(component)?
            .read_json(entity, FieldFilter::Saved)
    });
    let mut fields = in_file.unwrap_or_else(Json::object);
    if let Some(changed) = edits.changed_fields.get(component) {
        for (field, value) in changed.members() {
            fields.set(field, value.clone());
        }
    }
    fields
}

fn keep_first_value_of_changed(first: &mut Json, before: &Json, now: &Json) {
    let names: BTreeSet<_> = before
        .members()
        .keys()
        .chain(now.members().keys())
        .collect();
    for field in names {
        if before.get(field) != now.get(field) && !first.contains(field) {
            first.set(field, before[field].clone());
        }
    }
}

fn field_text(values: &Json, field: &str) -> String {
    match values.get(field) {
        Some(value) => value.to_compact_text(),
        None => "-".to_owned(),
    }
}

impl UndoStep {
    pub(super) fn new(source: EditSource, group: u64, runtime: &Runtime) -> Self {
        Self {
            source,
            group,
            scene_generation: runtime.scene_generation(),
            opening: runtime.scene_edits().opening,
            file_revision: runtime.scene_edits().file_revision(),
            entities: Vec::new(),
            scene_edits: BTreeMap::new(),
            tunings: BTreeMap::new(),
            looks: BTreeMap::new(),
            effects: BTreeMap::new(),
            prefab_files: BTreeMap::new(),
        }
    }

    pub fn source(&self) -> &EditSource {
        &self.source
    }
    pub fn group(&self) -> u64 {
        self.group
    }

    // Recording. Each is called before the change, unless its name says otherwise.

    pub(crate) fn record_scene_edits(&mut self, runtime: &Runtime, uuid: Uuid) {
        self.scene_edits.entry(uuid).or_insert_with(|| {
            let edits = runtime.scene_edits().find(uuid);
            edits.cloned().unwrap_or_default()
        });
    }

    fn touch(&mut self, runtime: &Runtime, uuid: Uuid) -> &mut EntityBefore {
        self.record_scene_edits(runtime, uuid);
        let known = self.entities.iter().position(|entity| entity.uuid == uuid);
        let place = known.unwrap_or_else(|| {
            self.entities.push(EntityBefore {
                uuid,
                done: Done::Edited,
                placement: runtime
                    .world
                    .entities()
                    .find_by_uuid(uuid)
                    .and_then(|id| runtime.world.get::<Prefab>(id))
                    .map(|prefab| prefab.placement),
                prefab_local_uuid: None,
                name: None,
                components: BTreeMap::new(),
            });
            self.entities.len() - 1
        });
        &mut self.entities[place]
    }

    /// `None` for an entity that the step spawned: it goes as a whole.
    fn touch_older(&mut self, runtime: &Runtime, entity: EntityId) -> Option<&mut EntityBefore> {
        let uuid = runtime.world.entities().uuid(entity)?;
        let record = self.touch(runtime, uuid);
        (!matches!(record.done, Done::Spawned { .. })).then_some(record)
    }

    pub(crate) fn record_fields(
        &mut self,
        runtime: &mut Runtime,
        entity: EntityId,
        component: &str,
        fields: &[&str],
    ) {
        let now = read_component(&runtime.world, entity, component);
        let uuid = runtime.world.entities().expect_uuid(entity);
        self.record_scene_edits(runtime, uuid);
        let edits = &self.scene_edits[&uuid];
        let in_scene = read_scene_fields(runtime.find_saved_scene(), uuid, component, edits);
        let Some(record) = self.touch_older(runtime, entity) else {
            return;
        };
        let known = record.components.entry(component.to_owned());
        let before = known.or_insert_with(|| ComponentBefore::of(now.as_ref()));
        let (ComponentBefore::Present(before), Some(now)) = (before, now) else {
            return;
        };
        if before.removed.is_some() {
            return;
        }
        for field in fields {
            let Some(value) = now.get(field) else {
                continue;
            };
            if before.fields.contains(field) {
                continue;
            }
            before.fields.set(field, value.clone());
            if let Some(kept) = in_scene.get(field).filter(|kept| *kept != value) {
                before.scene_fields.set(field, kept.clone());
            }
        }
    }

    pub(crate) fn record_component_removed(
        &mut self,
        runtime: &Runtime,
        entity: EntityId,
        component: &str,
    ) {
        let now = read_component(&runtime.world, entity, component);
        let Some(record) = self.touch_older(runtime, entity) else {
            return;
        };
        let known = record.components.entry(component.to_owned());
        let before = known.or_insert_with(|| ComponentBefore::of(now.as_ref()));
        if let ComponentBefore::Present(before) = before
            && before.removed.is_none()
        {
            before.removed = now;
        }
    }

    pub(crate) fn record_name(&mut self, runtime: &Runtime, entity: EntityId) {
        if let Some(record) = self.touch_older(runtime, entity) {
            let now = || runtime.world.name_of(entity).to_owned();
            record.name.get_or_insert_with(now);
        }
    }

    pub(crate) fn record_despawned(&mut self, runtime: &Runtime, entity: EntityId) {
        let world = &runtime.world;
        let uuid = world.entities().expect_uuid(entity);
        let record = self.touch(runtime, uuid);
        if !matches!(record.done, Done::Edited) {
            return;
        }
        let mut whole = world.entity_to_json(entity, FieldFilter::Saved);
        let live = world.entity_to_json(entity, FieldFilter::Editable);
        let components = whole.entry_object("components");
        for (component, values) in live["components"].members() {
            let Some(target) = components.get_mut(component) else {
                continue;
            };
            for (field, value) in values.members() {
                target.set(field, value.clone());
            }
        }
        let instance = find_instance_of(world, entity).filter(|instance| instance.root != entity);
        record.prefab_local_uuid = instance.and_then(|instance| instance.local_uuid);
        record.done = Done::Removed(Box::new(RemovedEntity {
            whole,
            slot: entity.index,
            at_runtime: world.is_spawned_at_runtime(entity),
        }));
    }

    /// Called right after the spawn, before it is among the scene's edits.
    pub(crate) fn record_spawned(&mut self, runtime: &Runtime, uuid: Uuid, at_runtime: bool) {
        self.record_scene_edits(runtime, uuid);
        if self.entities.iter().all(|entity| entity.uuid != uuid) {
            self.entities.push(EntityBefore {
                uuid,
                done: Done::Spawned { at_runtime },
                placement: None,
                prefab_local_uuid: None,
                name: None,
                components: BTreeMap::new(),
            });
        }
    }

    pub(crate) fn record_tuning_change(&mut self, tuning: &str, before: &Json, now: &Json) {
        let first = self.tunings.entry(tuning.to_owned());
        keep_first_value_of_changed(first.or_insert_with(Json::object), before, now);
    }

    pub(crate) fn record_look_change(&mut self, material: &str, before: &Json, now: &Json) {
        let first = self.looks.entry(material.to_owned());
        keep_first_value_of_changed(first.or_insert_with(Json::object), before, now);
    }

    pub(crate) fn record_effect_change(&mut self, path: &str, before: Json, now: Json) {
        if let Some(edit) = self.effects.get_mut(path) {
            edit.after = now;
        } else {
            let edit = EffectEdit { before, after: now };
            self.effects.insert(path.to_owned(), edit);
        }
    }

    pub(crate) fn record_prefab_file_write(&mut self, files: &FileSystem, path: &str) {
        if !self.prefab_files.contains_key(path) {
            let edit = PrefabFileEdit::before_write(files, path);
            self.prefab_files.insert(path.to_owned(), edit);
        }
    }
    pub(crate) fn note_prefab_file_written(&mut self, files: &FileSystem, path: &str) {
        if let Some(edit) = self.prefab_files.get_mut(path) {
            edit.note_written(files, path);
        }
    }
    /// Called after the write of a file that did not exist before.
    pub(crate) fn record_new_prefab_file(
        &mut self,
        files: &FileSystem,
        path: &str,
        new_folders: Vec<PathBuf>,
    ) {
        if let Some(edit) = self.prefab_files.get_mut(path) {
            edit.note_written(files, path);
        } else {
            let edit = PrefabFileEdit::of_new_file(files, path, new_folders);
            self.prefab_files.insert(path.to_owned(), edit);
        }
    }

    // Reading.

    pub fn is_empty(&self) -> bool {
        !self.changes_scene()
            && self.tunings.is_empty()
            && self.looks.is_empty()
            && self.effects.is_empty()
    }
    fn changes_scene(&self) -> bool {
        !self.entities.is_empty() || !self.prefab_files.is_empty()
    }
    pub fn is_of_open_scene(&self, runtime: &Runtime) -> bool {
        self.opening == runtime.scene_edits().opening
    }
    /// The game is in another scene, and Stop goes back to the one this step changed.
    pub fn waits_for_stop(&self, runtime: &Runtime) -> bool {
        self.changes_scene()
            && runtime
                .edits_of_left_scene()
                .is_some_and(|left| left.opening == self.opening)
    }
    /// The files of prefabs are part of the scene: its saved form points to them.
    pub(crate) fn forget_scene(&mut self) {
        self.entities.clear();
        self.scene_edits.clear();
        self.prefab_files.clear();
    }

    /// The scene's edits of these entities no longer list what their file holds already.
    pub(crate) fn forget_unchanged(&self, runtime: &mut Runtime) {
        if !self.scene_edits.is_empty() && self.is_of_open_scene(runtime) {
            runtime.forget_unchanged_edits(self.scene_edits.keys().copied());
        }
    }

    pub(super) fn find_entity(&self, uuid: Uuid) -> Option<&EntityBefore> {
        self.entities.iter().find(|entity| entity.uuid == uuid)
    }

    /// Whether the step changed the entity's field: its name without a component, all of the component without a field.
    pub fn changed(&self, entity: Uuid, component: Option<&str>, field: Option<&str>) -> bool {
        let Some(before) = self.find_entity(entity) else {
            return false;
        };
        if !matches!(before.done, Done::Edited) {
            return true;
        }
        let Some(component) = component else {
            return before.name.is_some();
        };
        match before.components.get(component) {
            None => false,
            Some(ComponentBefore::Missing) => true,
            Some(ComponentBefore::Present(present)) => {
                present.removed.is_some()
                    || field.is_some_and(|field| present.fields.contains(field))
            }
        }
    }

    pub(super) fn shares_target_with(&self, other: &Self) -> bool {
        fn share_key<K: Ord, V>(mine: &BTreeMap<K, V>, others: &BTreeMap<K, V>) -> bool {
            mine.keys().any(|key| others.contains_key(key))
        }
        share_key(&self.tunings, &other.tunings)
            || share_key(&self.looks, &other.looks)
            || share_key(&self.effects, &other.effects)
            || share_key(&self.prefab_files, &other.prefab_files)
            || share_key(&self.scene_edits, &other.scene_edits)
    }

    pub fn summarize(&self, runtime: &Runtime) -> UndoSummary {
        UndoSummary {
            entities: self.entities.len(),
            tunings: self.tunings.len(),
            materials: self.looks.len(),
            particle_effects: self.effects.len(),
            prefab_files: self.prefab_files.len(),
            is_of_replaced_scene: self.is_of_replaced_scene(runtime),
        }
    }
    pub(crate) fn is_of_replaced_scene(&self, runtime: &Runtime) -> bool {
        self.changes_scene() && !self.is_of_open_scene(runtime)
    }

    pub fn list_changes(&self, runtime: &Runtime) -> Vec<UndoChange> {
        let world = &runtime.world;
        let is_same_scene = self.is_of_open_scene(runtime);
        let mut changes = Vec::new();
        for before in &self.entities {
            let entity = world.entities().find_by_uuid(before.uuid);
            before.list_changes(world, entity.filter(|_| is_same_scene), &mut changes);
        }
        let mut list_fields = |target: &str, before: &Json, now: &Json| {
            for (field, value) in before.members() {
                let was_there = !value.is_null();
                changes.push(UndoChange {
                    target: target.to_owned(),
                    what: field.clone(),
                    before: field_text(if was_there { before } else { &Json::Null }, field),
                    now: field_text(now, field),
                });
            }
        };
        for (tuning, fields) in &self.tunings {
            let now = world.tuning_to_json(tuning, FieldFilter::Editable);
            list_fields(&format!("tuning {tuning}"), fields, &now);
        }
        for (path, fields) in &self.looks {
            let now = runtime.material_look(path).unwrap_or_default();
            list_fields(&format!("material {path}"), fields, &now);
        }
        changes.extend(self.effects.keys().map(|path| UndoChange {
            target: "particle effect".to_owned(),
            what: path.clone(),
            before: "before".to_owned(),
            now: "changed".to_owned(),
        }));
        changes.extend(self.prefab_files.iter().map(|(path, edit)| UndoChange {
            target: "prefab file".to_owned(),
            what: path.clone(),
            before: if edit.is_new_file() { "-" } else { "written" }.to_owned(),
            now: "changed".to_owned(),
        }));
        changes
    }
}

impl ComponentBefore {
    fn of(now: Option<&Json>) -> Self {
        match now {
            None => Self::Missing,
            Some(_) => Self::Present(PresentComponent {
                fields: Json::object(),
                scene_fields: Json::object(),
                removed: None,
            }),
        }
    }
}

impl EntityBefore {
    fn list_changes(&self, world: &World, entity: Option<EntityId>, changes: &mut Vec<UndoChange>) {
        let name = entity.map(|entity| world.name_of(entity));
        let removed_name = match &self.done {
            Done::Removed(removed) => removed.whole["name"].as_str(),
            _ => None,
        };
        let shown_name = name.or(removed_name).filter(|name| !name.is_empty());
        let target = shown_name.map_or_else(|| self.uuid.to_string(), str::to_owned);
        let mut push = |what: &str, before: &str, now: &str| {
            changes.push(UndoChange {
                target: target.clone(),
                what: what.to_owned(),
                before: before.to_owned(),
                now: now.to_owned(),
            });
        };
        let existence = if entity.is_some() { "exists" } else { "gone" };
        match self.done {
            Done::Spawned { .. } => return push("spawned", "-", existence),
            Done::Removed(_) => return push("removed", "exists", existence),
            Done::Edited => {}
        }
        if let Some(before) = &self.name {
            push("Name", before, name.unwrap_or("-"));
        }
        for (component, before) in &self.components {
            let now = entity.and_then(|entity| read_component(world, entity, component));
            match before {
                ComponentBefore::Missing => {
                    push(component, "-", if now.is_some() { "added" } else { "-" });
                }
                ComponentBefore::Present(before) if before.removed.is_some() => {
                    let now = if now.is_some() { "present" } else { "removed" };
                    push(component, "present", now);
                }
                ComponentBefore::Present(before) => {
                    let now = now.unwrap_or_default();
                    for (field, value) in before.fields.members() {
                        let what = format!("{component}.{field}");
                        push(&what, &value.to_compact_text(), &field_text(&now, field));
                    }
                }
            }
        }
    }
}
