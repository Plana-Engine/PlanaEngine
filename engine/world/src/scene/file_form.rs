//! The form that scenes and prefabs have in their files: without defaults, and with names in place of UUIDs.

use std::collections::{BTreeMap, BTreeSet};

use crate::components::RuntimeSpawned;
use crate::entity::EntityId;
use crate::links::change_links;
use crate::world::World;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::reader::JsonObjectReader;
use plana_core::uuid::{NIL_TEXT, Uuid};

fn entries_of(document: &mut Json) -> &mut [Json] {
    match document.get_mut("entities") {
        Some(Json::Array(entries)) => entries,
        _ => &mut [],
    }
}

fn count_names(entries: &[Json]) -> BTreeMap<String, usize> {
    let mut counts = BTreeMap::new();
    for name in entries
        .iter()
        .map(|entry| entry.str_or("name", ""))
        .filter(|name| !name.is_empty())
    {
        *counts.entry(name.to_owned()).or_insert(0) += 1;
    }
    counts
}

/// The UUID of an entity whose file entry has none.
fn uuid_from_name(prefix: &str, name: &str) -> String {
    Uuid::from_name(&format!("{prefix}{name}")).to_string()
}

const REQUIRED_GAME_MODULE: &str = "required_game_module";

/// Of the file of a scene or a prefab.
pub(crate) fn required_game_module_of(file: &Json) -> Option<&str> {
    let module = file.get(REQUIRED_GAME_MODULE)?.as_str()?;
    (!module.is_empty()).then_some(module)
}

pub(crate) fn read_required_game_module(file: &JsonObjectReader) -> Result<Option<String>> {
    let module = file.get::<String>(REQUIRED_GAME_MODULE)?;
    Ok(module.filter(|module| !module.is_empty()))
}

pub fn drop_default_fields(source: &World, document: &mut Json) {
    for entry in entries_of(document) {
        let Some(Json::Object(components)) = entry.get_mut("components") else {
            continue;
        };
        let is_instance = components.contains_key("Prefab");
        for (component, fields) in components {
            let Json::Object(fields) = fields else {
                continue;
            };
            if is_instance && component != "Transform" {
                continue;
            }
            if let Some(pool) = source.pool_by_name(component) {
                let defaults = pool.default_json();
                fields.retain(|key, value| {
                    (is_instance && matches!(key.as_str(), "rotation" | "scale"))
                        || defaults.get(key) != Some(value)
                });
            }
        }
    }
}

/// `name_prefix` goes before the name when a UUID is made from it.
pub fn to_file_form(source: &World, document: &mut Json, name_prefix: &str) {
    drop_default_fields(source, document);
    let entries = entries_of(document);
    let counts = count_names(entries);
    let mut name_of = BTreeMap::new();
    for entry in &mut *entries {
        let (name, uuid) = (
            entry.str_or("name", "").to_owned(),
            entry.str_or("uuid", "").to_owned(),
        );
        if counts.get(&name) != Some(&1) || uuid.is_empty() || Uuid::is_written_as(&name) {
            continue;
        }
        if uuid == uuid_from_name(name_prefix, &name) {
            entry.remove("uuid");
        }
        name_of.insert(uuid, name);
    }
    for components in entries
        .iter_mut()
        .filter_map(|entry| entry.get_mut("components"))
    {
        change_links(source, components, |_, _, text| name_of.get(text).cloned());
    }
}

/// Gives every entry its UUID, and every link the UUID in place of the name.
pub fn resolve_file_names(source: &World, document: &mut Json, name_prefix: &str) -> Result<()> {
    let entries = entries_of(document);
    let counts = count_names(entries);
    let mut uuid_of = BTreeMap::new();
    for entry in entries.iter_mut().filter(|entry| entry.is_object()) {
        let name = entry.str_or("name", "").to_owned();
        if counts.get(&name) != Some(&1) {
            continue;
        }
        if !entry.contains("uuid") {
            entry.set("uuid", uuid_from_name(name_prefix, &name));
        }
        if let Some(uuid) = entry["uuid"].as_str() {
            uuid_of.insert(name, uuid.to_owned());
        }
    }
    for entry in entries {
        let entry_name = entry.str_or("name", "").to_owned();
        let Some(components) = entry.get_mut("components") else {
            continue;
        };
        let mut problem = None;
        change_links(source, components, |component, label, text| {
            if problem.is_some() || text.is_empty() || Uuid::is_written_as(text) {
                return None;
            }
            let uuid = uuid_of.get(text).cloned();
            if uuid.is_none() {
                let reason = if counts.contains_key(text) {
                    "names more than one entity of this file; refer to it by uuid"
                } else {
                    "is neither a uuid nor the name of an entity of this file (an entity of another file is referred \
                     to by uuid)"
                };
                problem = Some(format!(
                    "entity '{entry_name}': {component}.{label} '{text}' {reason}"
                ));
            }
            uuid
        });
        if let Some(problem) = problem {
            return Err(Error::invalid(problem));
        }
    }
    Ok(())
}

/// Unsets the links to entities that the game spawned: no scene file has them.
pub fn clear_runtime_links(world: &World, components: &mut Json) {
    let spawned = world.query::<(EntityId, &RuntimeSpawned)>().into_iter();
    let uuids: BTreeSet<_> = spawned
        .filter_map(|(entity, _)| Some(world.entities().uuid(entity)?.to_string()))
        .collect();
    if !uuids.is_empty() {
        clear_links(components, &uuids);
    }
}

fn clear_links(value: &mut Json, uuids: &BTreeSet<String>) {
    match value {
        Json::String(text) if uuids.contains(text) => NIL_TEXT.clone_into(text),
        Json::Array(elements) => elements
            .iter_mut()
            .for_each(|element| clear_links(element, uuids)),
        Json::Object(members) => members
            .values_mut()
            .for_each(|member| clear_links(member, uuids)),
        _ => {}
    }
}
