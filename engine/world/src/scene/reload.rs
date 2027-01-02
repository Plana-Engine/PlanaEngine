//! Changes a running scene as its file changed, and keeps what the game did meanwhile.

use std::collections::{BTreeMap, BTreeSet};

use super::{
    PlacedPrefab, SceneEntry, SceneFile, apply_saved_components, expand_placed_prefabs,
    instance_members, load_scene, prefab_root_components, resolve_file_names, spawn_entry,
    staging_world,
};
use crate::components::Name;
use crate::entity::EntityId;
use crate::links::{find_changed_fields, leave_out_removed_components, uuid_of_entry};
use crate::prefab::{Prefab, is_instance_root_component};
use crate::world::World;
use log::warn;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::uuid::Uuid;

type EntriesByUuid<'a> = BTreeMap<Uuid, &'a Json>;

fn prefab_path_of(components: &Json) -> &str {
    components["Prefab"].str_or("path", "")
}

/// A patch of its components would leave the old prefab's parts behind and bring in none of the new one's, so an
/// entity whose file entry changed to another prefab (or to or from none) is made again as a whole.
fn despawn_entities_of_changed_prefabs(
    world: &mut World,
    entries: &[SceneEntry],
    previous: &EntriesByUuid,
) -> BTreeSet<Uuid> {
    let mut despawned = BTreeSet::new();
    for entry in entries {
        let Some(entity) = world.entities().find_by_uuid(entry.uuid) else {
            continue;
        };
        let new_path = prefab_path_of(&entry.components);
        let live_path = world
            .get::<Prefab>(entity)
            .map_or("", |marker| marker.path.as_str());
        let changed_in_file = previous
            .get(&entry.uuid)
            .is_none_or(|old| prefab_path_of(&old["components"]) != new_path);
        if changed_in_file && live_path != new_path {
            let members = world.with_descendants(&[entity]);
            despawned.extend(
                members
                    .into_iter()
                    .filter_map(|member| world.entities().uuid(member)),
            );
            world.despawn(entity);
        }
    }
    despawned
}

fn find_changed_components(world: &World, previous: &Json, current: &Json) -> Json {
    let mut changed = Json::object();
    for (component, fields) in current.members() {
        match previous.get(component) {
            Some(old) if old.is_object() && fields.is_object() => {
                let fields = find_changed_fields(world, component, old, fields);
                if !fields.is_empty() {
                    changed.set(component, fields);
                }
            }
            _ => changed.set(component, fields.clone()),
        }
    }
    changed
}

fn remove_components_missing_in_file(
    world: &mut World,
    entity: EntityId,
    components: &Json,
    previous: Option<&Json>,
) {
    for info in world.component_types() {
        let name = info.name;
        let added_while_live = previous.is_some_and(|previous| !previous.contains(name));
        if name == "Name" || info.runtime_only || components.contains(name) || added_while_live {
            continue;
        }
        if let Err(error) = world.remove_components_by_name(entity, &[name.to_owned()]) {
            warn!("Scene reload kept {name}: {error}");
        }
    }
}

/// What the scene file no longer sets on the instance goes back to what the prefab says.
fn restore_dropped_references(
    world: &World,
    from_prefab: &Json,
    previous: &Json,
    current: &Json,
    changed: &mut Json,
) {
    for (component, previous_fields) in previous.members() {
        let Some(prefab_fields) = from_prefab
            .get(component)
            .filter(|_| !is_instance_root_component(component))
        else {
            continue;
        };
        let current_fields = &current[component];
        let defaults = find_changed_fields(world, component, previous_fields, &Json::object());
        for (key, default) in defaults
            .members()
            .iter()
            .filter(|(key, _)| !current_fields.contains(key))
        {
            let value = prefab_fields.get(key).unwrap_or(default).clone();
            changed.entry_object(component).set(key, value);
        }
    }
}

/// Returns whether it wrote the `Transform`.
fn patch_entity_from_entry(
    world: &mut World,
    entity: EntityId,
    entry: &SceneEntry,
    previous: Option<&Json>,
) -> Result<bool> {
    if previous.is_none_or(|previous| previous.str_or("name", "") != entry.name) {
        if entry.name.is_empty() {
            world.remove::<Name>(entity);
        } else {
            world.insert(
                entity,
                Name {
                    name: entry.name.clone(),
                },
            );
        }
    }
    let previous = previous.and_then(|previous| previous.get("components"));
    let mut changed = previous.map_or_else(
        || entry.components.clone(),
        |old| find_changed_components(world, old, &entry.components),
    );
    let mut expected = entry.components.clone();
    if entry.components.contains("Prefab") {
        let from_prefab = prefab_root_components(world, entity);
        let placement = crate::prefab::PlacementOverrides::read(&entry.components["Transform"]);
        if let Some(prefab) = world.get_mut::<Prefab>(entity) {
            prefab.placement = placement;
        }
        if from_prefab.contains("Transform")
            || previous.is_some_and(|old| old.contains("Transform"))
        {
            expected.entry_object("Transform");
            let defaults = world
                .pool_by_name("Transform")
                .expect("registered Transform")
                .default_json();
            for key in ["position", "rotation", "scale"] {
                if !entry.components["Transform"].contains(key)
                    && previous.is_none_or(|old| old["Transform"].contains(key))
                {
                    let value = from_prefab["Transform"]
                        .get(key)
                        .filter(|_| key != "position")
                        .unwrap_or(&defaults[key]);
                    changed.entry_object("Transform").set(key, value.clone());
                }
            }
        }
        if let Some(previous) = previous {
            restore_dropped_references(
                world,
                &from_prefab,
                previous,
                &entry.components,
                &mut changed,
            );
        }
        let of_prefab = from_prefab
            .members()
            .iter()
            .filter(|(component, _)| !is_instance_root_component(component));
        of_prefab.for_each(|(component, fields)| expected.set(component, fields.clone()));
    }
    if let Some(previous) = previous {
        leave_out_removed_components(world, entity, previous, &mut changed);
    }
    apply_saved_components(world, entity, &changed)?;
    remove_components_missing_in_file(world, entity, &expected, previous);
    Ok(changed.contains("Transform"))
}

/// `previous` is the file as it was when the scene was read last; without it, every entity counts as the file's.
/// Returns the entities that were there and whose `Transform` it wrote.
pub fn hot_reload_scene(
    world: &mut World,
    file: &Json,
    previous: Option<&Json>,
) -> Result<Vec<EntityId>> {
    let mut root = file.clone();
    resolve_file_names(world, &mut root, "")?;
    let mut previous_root = previous.cloned().unwrap_or_default();
    if let Err(error) = resolve_file_names(world, &mut previous_root, "") {
        warn!("The scene text before this reload has a broken link: {error}");
    }
    let scene = SceneFile::read(&root)?;
    load_scene(&mut staging_world(world), &root)?;

    let previous_entries: EntriesByUuid = previous_root["entities"]
        .elements()
        .iter()
        .filter_map(|entry| Some((uuid_of_entry(entry)?, entry)))
        .collect();
    world.scene_name.clone_from(&scene.name);
    world
        .required_game_module
        .clone_from(&scene.required_game_module);
    let made_again = despawn_entities_of_changed_prefabs(world, &scene.entities, &previous_entries);

    let mut moved = Vec::new();
    let mut placed: Vec<PlacedPrefab> = Vec::new();
    for entry in &scene.entities {
        let previous = previous_entries.get(&entry.uuid).copied();
        match world.entities().find_by_uuid(entry.uuid) {
            Some(existing) => {
                if patch_entity_from_entry(world, existing, entry, previous)? {
                    moved.push(existing);
                }
            }
            // The game or an edit removed it.
            None if previous.is_some() && !made_again.contains(&entry.uuid) => {}
            None => spawn_entry(world, entry, &mut placed)?,
        }
    }
    // Loading the staging world above told what is missing.
    expand_placed_prefabs(world, &placed);

    let mut kept = instance_members(world);
    kept.extend(scene.entities.iter().map(|entry| entry.uuid));
    for entity in world.entities().all() {
        let Some(uuid) = world.entities().uuid(entity) else {
            continue;
        };
        let was_from_file = previous.is_none() || previous_entries.contains_key(&uuid);
        if was_from_file && !kept.contains(&uuid) {
            world.despawn(entity);
        }
    }
    world.sync_transforms();
    Ok(moved)
}
