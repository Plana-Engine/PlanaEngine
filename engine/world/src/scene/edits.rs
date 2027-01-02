//! What someone changed in an open scene since its file was read, so that a save writes only that.

use std::collections::{BTreeMap, BTreeSet};

use super::{clear_runtime_links, make_scene_entry};
use crate::entity::EntityId;
use crate::links::{parent_of_entry, parse_link, uuid_of_entry};
use crate::world::World;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum EditKind {
    #[default]
    Changed,
    Spawned,
    Despawned,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct EntityEdits {
    pub kind: EditKind,
    /// Of a spawned entity that takes the UUID of one the file holds.
    pub replaces_file_entry: bool,
    /// The whole file entry of a spawned entity.
    pub spawned_entry: Json,
    /// The new name of a changed entity, once it was renamed; the last one of a despawned entity.
    pub name: Option<String>,
    pub changed_fields: BTreeMap<String, Json>,
    pub removed_components: BTreeSet<String>,
    /// The `record_count` of the last edit of "name", of a component ("Light") and of its field ("light.color").
    pub recorded_at: BTreeMap<String, u64>,
    /// Of a spawned entity that goes into the prefab of the instance above it.
    pub prefab_local_uuid: Option<Uuid>,
}

fn field_key(component: &str, field: &str) -> String {
    format!("{component}.{field}")
}

impl EntityEdits {
    pub fn is_empty(&self) -> bool {
        self.kind == EditKind::Changed
            && self.name.is_none()
            && self.changed_fields.is_empty()
            && self.removed_components.is_empty()
    }

    pub fn is_spawned(&self) -> bool {
        self.kind == EditKind::Spawned
    }
    pub fn is_despawned(&self) -> bool {
        self.kind == EditKind::Despawned
    }

    /// The name that the edits give the entity.
    pub fn new_name(&self) -> Option<&str> {
        if self.is_spawned() {
            self.spawned_entry["name"].as_str()
        } else {
            self.name.as_deref()
        }
    }
    fn set_name(&mut self, name: &str) {
        if self.is_spawned() {
            self.spawned_entry.set("name", name);
        } else {
            self.name = Some(name.to_owned());
        }
    }

    /// Adds the edits another instance has of the same prefab entity. The newer one wins where both set a value; gives
    /// how many values lost to another one.
    pub(crate) fn merge_newer(&mut self, other: &Self) -> usize {
        if self.is_despawned() || other.is_despawned() {
            let lost = usize::from(self.kind != other.kind);
            if !self.is_despawned() {
                *self = other.clone();
            }
            return lost;
        }
        let mine_at = std::mem::take(&mut self.recorded_at);
        // No record is older than any.
        let is_newer = |key: &str| other.recorded_at.get(key) > mine_at.get(key);
        let take = |values: &mut Json, name: &str, value: &Json, key: &str| {
            let differs = values.get(name).is_some_and(|mine| mine != value);
            if !values.contains(name) || (differs && is_newer(key)) {
                values.set(name, value.clone());
            }
            usize::from(differs)
        };
        let mut lost = 0;
        if let Some(name) = other.new_name() {
            let differs = self.new_name().is_some_and(|mine| mine != name);
            lost += usize::from(differs);
            if self.new_name().is_none() || (differs && is_newer("name")) {
                self.set_name(name);
            }
        }
        for component in &other.removed_components {
            if self.changed_fields.contains_key(component) {
                lost += 1;
                if !is_newer(component) {
                    continue;
                }
                self.changed_fields.remove(component);
            }
            self.removed_components.insert(component.clone());
        }
        for (component, fields) in &other.changed_fields {
            if self.removed_components.contains(component) {
                lost += 1;
                if !is_newer(component) {
                    continue;
                }
                self.removed_components.remove(component);
            }
            let mine = self
                .changed_fields
                .entry(component.clone())
                .or_insert_with(Json::object);
            for (field, value) in fields.members() {
                lost += take(mine, field, value, &field_key(component, field));
            }
        }
        self.recorded_at = mine_at;
        for (key, &count) in &other.recorded_at {
            let mine = self.recorded_at.entry(key.clone()).or_default();
            *mine = count.max(*mine);
        }
        lost
    }

    /// Where the values of a component are: in the entry of a spawned entity, or among the changed fields.
    fn fields_of(&mut self, component: &str) -> &mut Json {
        if self.is_spawned() {
            self.spawned_entry
                .entry_object("components")
                .entry_object(component)
        } else {
            self.changed_fields
                .entry(component.to_owned())
                .or_insert_with(Json::object)
        }
    }

    fn apply_to(&self, entry: &mut Json) {
        if let Some(name) = &self.name {
            entry.set("name", name);
        }
        let stored = entry.entry_object("components");
        self.removed_components
            .iter()
            .for_each(|removed| stored.remove(removed));
        let instance = stored.contains("Prefab");
        for (component, fields) in &self.changed_fields {
            let stored = stored.entry_object(component);
            for (field, value) in fields.members() {
                if instance
                    && component == "Transform"
                    && matches!(field.as_str(), "rotation" | "scale")
                    && value.is_null()
                {
                    stored.remove(field);
                } else {
                    stored.set(field, value.clone());
                }
            }
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct SceneEditSet {
    entities: BTreeMap<Uuid, EntityEdits>,
    record_count: u64,
    file_revision: u64,
    /// Which opening of a scene the edits belong to: the same one while play, a rewind or a restart loads that scene
    /// again. Zero for edits of no open scene.
    pub opening: u64,
}

fn collect_uuids(value: &Json, found: &mut BTreeSet<Uuid>) {
    match value {
        Json::Array(elements) => elements
            .iter()
            .for_each(|element| collect_uuids(element, found)),
        Json::Object(members) => members
            .values()
            .for_each(|member| collect_uuids(member, found)),
        Json::String(text) => found.extend(parse_link(text)),
        _ => {}
    }
}

impl SceneEditSet {
    /// Calls `edit` with the edits of an entity that the scene file holds; one that the game spawned no save writes.
    fn record(
        &mut self,
        source: &World,
        entity: EntityId,
        edit: impl FnOnce(&mut EntityEdits, u64),
    ) {
        self.record_count += 1;
        if source.is_spawned_at_runtime(entity) {
            return;
        }
        if let Some(uuid) = source.entities().uuid(entity) {
            edit(self.entities.entry(uuid).or_default(), self.record_count);
        }
    }

    pub fn record_spawn(
        &mut self,
        source: &World,
        entity: EntityId,
        prefab_local_uuid: Option<Uuid>,
    ) {
        self.record(source, entity, |edits, _| {
            *edits = EntityEdits {
                kind: EditKind::Spawned,
                replaces_file_entry: edits.is_despawned() || edits.replaces_file_entry,
                spawned_entry: make_scene_entry(source, entity),
                prefab_local_uuid,
                ..EntityEdits::default()
            };
        });
    }

    pub fn record_fields(
        &mut self,
        source: &World,
        entity: EntityId,
        component: &str,
        fields: &[&str],
    ) {
        if component == "Name" {
            return self.record_name(source, entity);
        }
        let pool = source
            .pool_by_name(component)
            .filter(|pool| !pool.info().runtime_only);
        let Some(mut whole) = pool.and_then(|pool| pool.read_json(entity, FieldFilter::Saved))
        else {
            self.record_count += 1;
            return;
        };
        clear_runtime_links(source, &mut whole);
        self.record(source, entity, |edits, now| {
            // Added back after a removal: the file's old values are gone, so every field counts as changed.
            let added_back = edits.removed_components.remove(component);
            let changed = edits.fields_of(component);
            if added_back {
                *changed = Json::object();
            }
            let mut recorded = vec![component.to_owned()];
            for (field, value) in whole.members() {
                if added_back || fields.contains(&&**field) {
                    changed.set(field, value.clone());
                    recorded.push(field_key(component, field));
                }
            }
            edits
                .recorded_at
                .extend(recorded.into_iter().map(|key| (key, now)));
        });
    }

    /// Undo may remove an override even after a save. Null in the edit log deletes the key from the file.
    pub fn restore_inheritance(
        &mut self,
        uuid: Uuid,
        placement: crate::prefab::PlacementOverrides,
        fields: &[&str],
    ) {
        let Some(edits) = self.entities.get_mut(&uuid) else {
            return;
        };
        let spawned = edits.is_spawned();
        for (key, explicit) in [("rotation", placement.rotation), ("scale", placement.scale)] {
            if !explicit && fields.contains(&key) {
                let transform = edits.fields_of("Transform");
                if spawned {
                    transform.remove(key);
                } else {
                    transform.set(key, Json::Null);
                }
            }
        }
    }

    /// Writes other values, by component and field, for fields already recorded.
    pub fn replace_recorded_fields(&mut self, uuid: Uuid, components: &Json) {
        let Some(edits) = self.entities.get_mut(&uuid) else {
            return;
        };
        for (component, fields) in components.members() {
            let recorded = edits.fields_of(component);
            fields
                .members()
                .iter()
                .for_each(|(field, value)| recorded.set(field, value.clone()));
        }
    }

    pub fn record_name(&mut self, source: &World, entity: EntityId) {
        self.record(source, entity, |edits, now| {
            edits.set_name(source.name_of(entity));
            edits.recorded_at.insert("name".to_owned(), now);
        });
    }

    pub fn record_component_removed(&mut self, source: &World, entity: EntityId, component: &str) {
        self.record(source, entity, |edits, now| {
            edits.changed_fields.remove(component);
            edits.recorded_at.insert(component.to_owned(), now);
            if edits.is_spawned()
                && let Some(components) = edits.spawned_entry.get_mut("components")
            {
                components.remove(component);
                // The entry of a prefab instance lists only what the scene owns, so the prefab file must hear of
                // the removal.
                if !components.contains("Prefab") {
                    return;
                }
            }
            edits.removed_components.insert(component.to_owned());
        });
    }

    /// Called while the entity is still alive.
    pub fn record_despawned(&mut self, source: &World, entity: EntityId) {
        if source.is_spawned_at_runtime(entity) {
            self.record_count += 1;
            return;
        }
        let uuid = source.entities().expect_uuid(entity);
        self.record_despawned_uuid(uuid, source.name_of(entity));
    }

    pub fn record_despawned_uuid(&mut self, uuid: Uuid, name: &str) {
        self.record_count += 1;
        let file_has_it = self
            .entities
            .get(&uuid)
            .is_none_or(|edits| !edits.is_spawned() || edits.replaces_file_entry);
        if !file_has_it {
            self.entities.remove(&uuid);
            return;
        }
        let edits = EntityEdits {
            kind: EditKind::Despawned,
            name: Some(name.to_owned()).filter(|name| !name.is_empty()),
            ..EntityEdits::default()
        };
        self.entities.insert(uuid, edits);
    }

    pub fn discard_entity_edits(&mut self, uuid: Uuid) {
        self.record_count += 1;
        self.entities.remove(&uuid);
    }

    /// Drops the values of components and fields that `world` does not know: another build of the game wrote them, and
    /// no file could take them.
    pub fn forget_unknown_types(&mut self, world: &World) {
        let keep_known = |component: &str, fields: &mut Json| {
            let Some(pool) = world.pool_by_name(component) else {
                return false;
            };
            let known = &pool.info().fields;
            fields
                .members_mut()
                .retain(|key, _| known.iter().any(|field| field.key == key));
            true
        };
        self.entities.retain(|_, edits| {
            edits.changed_fields.retain(|component, fields| {
                let had_fields = !fields.members().is_empty();
                // Without a field it is a component that was added with its defaults.
                keep_known(component, fields) && !(had_fields && fields.members().is_empty())
            });
            if let Some(components) = edits.spawned_entry.get_mut("components") {
                components
                    .members_mut()
                    .retain(|name, fields| keep_known(name, fields));
            }
            let removed = &edits.removed_components;
            edits.recorded_at.retain(|key, _| {
                let component = key.split('.').next().unwrap_or(key);
                key == "name"
                    || removed.contains(component)
                    || world.pool_by_name(component).is_some()
            });
            !edits.is_empty()
        });
    }

    /// Drops what the entity's edits set to the value that `saved`, the scene as its file has it, holds already.
    pub fn forget_unchanged(&mut self, saved: &World, uuid: Uuid) {
        let (Some(edits), Some(in_file)) = (
            self.entities.get_mut(&uuid),
            saved.entities().find_by_uuid(uuid),
        ) else {
            return;
        };
        if edits.kind != EditKind::Changed {
            return;
        }
        let whole = saved.entity_to_json(in_file, FieldFilter::Saved);
        let placement = saved
            .get::<crate::prefab::Prefab>(in_file)
            .map(|prefab| prefab.placement);
        let components = &whole["components"];
        edits
            .name
            .take_if(|name| whole["name"].as_str() == Some(name));
        edits
            .removed_components
            .retain(|component| components.contains(component));
        edits.changed_fields.retain(|component, fields| {
            let Some(before) = components.get(component) else {
                return true;
            };
            fields.members_mut().retain(|field, value| {
                if component == "Transform"
                    && let Some(placement) = placement
                    && placement.inherits(field)
                {
                    return !value.is_null();
                }
                before.get(field) != Some(value)
            });
            !fields.is_empty()
        });
        if edits.is_empty() {
            self.entities.remove(&uuid);
        }
        self.record_count += 1;
    }

    pub fn is_empty(&self) -> bool {
        self.entities.is_empty()
    }
    pub fn len(&self) -> usize {
        self.entities.len()
    }
    /// Gives each entity its earlier edits (empty ones for none) as one more change: the counts keep going up.
    pub fn go_back_to(&mut self, earlier: &BTreeMap<Uuid, EntityEdits>) {
        for (&uuid, edits) in earlier {
            self.set(uuid, edits.clone());
        }
        self.record_count += 1;
    }
    pub fn note_files_written(&mut self) {
        self.file_revision += 1;
    }
    pub fn file_revision(&self) -> u64 {
        self.file_revision
    }
    pub fn record_count(&self) -> u64 {
        self.record_count
    }

    pub fn iter(&self) -> impl Iterator<Item = (Uuid, &EntityEdits)> {
        self.entities.iter().map(|(&uuid, edits)| (uuid, edits))
    }
    pub fn find(&self, uuid: Uuid) -> Option<&EntityEdits> {
        self.entities.get(&uuid)
    }
    pub fn set(&mut self, uuid: Uuid, edits: EntityEdits) {
        if edits.is_empty() {
            self.entities.remove(&uuid);
        } else {
            self.entities.insert(uuid, edits);
        }
    }

    /// `picked` and the edits a file saved with only those would miss: the new entities they point to, and the edits
    /// of what the file still keeps under an entity they delete.
    pub fn collect_with_save_dependencies(&self, scene: &Json, picked: &[Uuid]) -> Vec<Uuid> {
        let mut file_children = BTreeMap::<Uuid, Vec<Uuid>>::new();
        for entry in scene["entities"].elements() {
            if let (Some(uuid), Some(parent)) = (uuid_of_entry(entry), parent_of_entry(entry)) {
                file_children.entry(parent).or_default().push(uuid);
            }
        }
        let mut saved = Vec::new();
        let add = |saved: &mut Vec<Uuid>, uuid: Uuid| {
            if self.entities.contains_key(&uuid) && !saved.contains(&uuid) {
                saved.push(uuid);
            }
        };
        picked.iter().for_each(|&uuid| add(&mut saved, uuid));
        let mut visited = 0;
        while let Some(&uuid) = saved.get(visited) {
            visited += 1;
            let edits = &self.entities[&uuid];
            if edits.is_despawned() || edits.replaces_file_entry {
                file_children
                    .get(&uuid)
                    .into_iter()
                    .flatten()
                    .for_each(|&child| add(&mut saved, child));
            }
            let mut links = BTreeSet::new();
            collect_uuids(&edits.spawned_entry, &mut links);
            edits
                .changed_fields
                .values()
                .for_each(|fields| collect_uuids(fields, &mut links));
            for link in links {
                if self.find(link).is_some_and(EntityEdits::is_spawned) {
                    add(&mut saved, link);
                }
            }
        }
        saved
    }

    /// Returns the edited entities that the file does not have; their edits were left out.
    pub fn apply_to(&self, scene: &mut Json) -> Vec<Uuid> {
        if !scene["entities"].is_array() {
            scene.set("entities", Json::array());
        }
        let Some(Json::Array(entries)) = scene.get_mut("entities") else {
            return Vec::new();
        };
        let mut skipped = Vec::new();
        for (&uuid, edits) in &self.entities {
            let place = entries
                .iter()
                .position(|entry| uuid_of_entry(entry) == Some(uuid));
            match (edits.kind, place) {
                (EditKind::Despawned, Some(place)) => {
                    entries.remove(place);
                }
                (EditKind::Despawned, None) => {}
                (EditKind::Spawned, Some(place)) => {
                    entries[place] = edits.spawned_entry.clone();
                }
                (EditKind::Spawned, None) => entries.push(edits.spawned_entry.clone()),
                (EditKind::Changed, Some(place)) => edits.apply_to(&mut entries[place]),
                (EditKind::Changed, None) => skipped.push(uuid),
            }
        }
        skipped
    }

    pub fn inspect(&self) -> Json {
        let describe = |(uuid, edits): (&Uuid, &EntityEdits)| {
            let spawned = edits.spawned_entry["components"].members().keys().cloned();
            let changed = edits.changed_fields.iter().flat_map(|(component, fields)| {
                fields
                    .members()
                    .keys()
                    .map(|field| field_key(component, field))
            });
            let mut item = json_object! {
                "uuid": uuid.to_string(),
                "spawned": edits.is_spawned(),
                "despawned": edits.is_despawned(),
                "components": spawned.chain(changed).collect::<Vec<_>>(),
                "removed_components": edits.removed_components.iter().cloned().collect::<Vec<_>>(),
            };
            if edits.kind == EditKind::Changed && edits.name.is_some() {
                item.set("name_changed", true);
            }
            item
        };
        json_object! { "entities": Json::Array(self.entities.iter().map(describe).collect()) }
    }

    pub fn to_json(&self) -> Json {
        // Only the order matters to a later read, so the same edits give the same file.
        let counts: BTreeSet<_> = self
            .entities
            .values()
            .flat_map(|edits| edits.recorded_at.values())
            .collect();
        let place_of: BTreeMap<_, _> = counts.into_iter().zip(1_u64..).collect();
        let write = |(uuid, edits): (&Uuid, &EntityEdits)| {
            let recorded_at = edits
                .recorded_at
                .iter()
                .map(|(key, at)| (key.clone(), Json::from(place_of[at])));
            let mut header = Json::object();
            header
                .members_mut()
                .clone_from(edits.spawned_entry.members());
            if let Some(name) = &edits.name {
                header.set("name", name);
            }
            json_object! {
                "uuid": uuid.to_string(),
                "spawned": edits.is_spawned(),
                "despawned": edits.is_despawned(),
                "replaces_file_entry": edits.replaces_file_entry,
                "header": header,
                "changed_fields": Json::Object(edits.changed_fields.clone()),
                "removed_components": edits.removed_components.iter().cloned().collect::<Vec<_>>(),
                "recorded_at": Json::Object(recorded_at.collect()),
                "prefab_local_uuid": edits.prefab_local_uuid.map_or_else(String::new, |uuid| uuid.to_string()),
            }
        };
        json_object! { "entities": Json::Array(self.entities.iter().map(write).collect()) }
    }

    pub fn from_json(root: &Json) -> Result<Self> {
        let entities = read_object(root, "scene_edits", |root| Ok(root.find("entities")))?;
        let entities = match entities {
            None => &[],
            Some(Json::Array(entities)) => entities.as_slice(),
            Some(_) => bail!("scene_edits.entities: expected an array"),
        };
        let mut set = Self::default();
        for (index, item) in entities.iter().enumerate() {
            let path = format!("scene_edits.entities[{index}]");
            let entry = read_object(item, &*path, RecordedEdits::read)?;
            let Some((uuid, edits)) = entry.into_edits() else {
                bail!("{path}: not a recorded entity edit");
            };
            set.record_count = edits
                .recorded_at
                .values()
                .copied()
                .fold(set.record_count, u64::max);
            set.set(uuid, edits);
        }
        Ok(set)
    }
}

/// An entity's edits as `SceneEdits::to_json` writes them.
struct RecordedEdits {
    uuid: String,
    spawned: bool,
    despawned: bool,
    replaces_file_entry: bool,
    removed_components: Vec<String>,
    prefab_local_uuid: String,
    header: Json,
    changed_fields: Json,
    recorded_at: Json,
}

impl RecordedEdits {
    fn read(entry: &JsonObjectReader) -> Result<Self> {
        let object = |key| entry.find(key).cloned().unwrap_or_else(Json::object);
        Ok(Self {
            uuid: entry.required("uuid")?,
            spawned: entry.get_or_default("spawned")?,
            despawned: entry.get_or_default("despawned")?,
            replaces_file_entry: entry.get_or_default("replaces_file_entry")?,
            removed_components: entry.get_or_default("removed_components")?,
            prefab_local_uuid: entry.get_or_default("prefab_local_uuid")?,
            header: object("header"),
            changed_fields: object("changed_fields"),
            recorded_at: object("recorded_at"),
        })
    }

    fn into_edits(self) -> Option<(Uuid, EntityEdits)> {
        let uuid = parse_link(&self.uuid)?;
        let (Json::Object(_), Json::Object(changed_fields), Json::Object(recorded_at)) =
            (&self.header, self.changed_fields, self.recorded_at)
        else {
            return None;
        };
        let kind = match (self.spawned, self.despawned) {
            (true, true) => return None,
            (true, false) => EditKind::Spawned,
            (false, true) => EditKind::Despawned,
            (false, false) => EditKind::Changed,
        };
        let mut edits = EntityEdits {
            kind,
            replaces_file_entry: self.replaces_file_entry,
            changed_fields,
            removed_components: self.removed_components.into_iter().collect(),
            recorded_at: recorded_at
                .into_iter()
                .map(|(key, count)| (key, count.as_u64().unwrap_or(0)))
                .collect(),
            prefab_local_uuid: parse_link(&self.prefab_local_uuid),
            ..EntityEdits::default()
        };
        if edits.is_spawned() {
            edits.spawned_entry = self.header;
        } else {
            edits.name = self.header["name"].as_str().map(str::to_owned);
        }
        Some((uuid, edits))
    }
}
