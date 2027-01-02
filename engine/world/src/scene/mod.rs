//! Scene files: how a world is written, read, and changed while it runs when its file changes.

mod difference;
pub mod edits;
mod file_form;
mod reload;

use std::collections::BTreeSet;

pub use difference::apply_world_difference;
pub use file_form::{clear_runtime_links, drop_default_fields, resolve_file_names, to_file_form};
pub(crate) use file_form::{read_required_game_module, required_game_module_of};
pub use reload::hot_reload_scene;

use crate::components::ChildOf;
use crate::entity::EntityId;
use crate::links::{is_link_field, parse_link};
use crate::prefab::{Prefab, is_instance_root_component, take_scene_references};
use crate::world::World;
use log::{error, warn};
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::reflect::FieldFilter;
use plana_core::uuid::{NIL_TEXT, Uuid};
use plana_core::{bail, json_object};

pub const SCHEMA_VERSION: i32 = 5;

struct SceneEntry {
    uuid: Uuid,
    name: String,
    components: Json,
}

struct SceneFile {
    name: String,
    required_game_module: Option<String>,
    entities: Vec<SceneEntry>,
}

impl SceneEntry {
    fn read(entry: &JsonObjectReader) -> Result<Self> {
        if entry.has("tag") {
            return Err(entry.error(
                "tag",
                "is now the Tag component; run scripts/content/migrate_scenes.py on the scene",
            ));
        }
        let uuid: Option<String> = entry.get("uuid")?;
        let name: String = entry.get_or_default("name")?;
        let components = match entry.find("components") {
            Some(found) if !found.is_object() => {
                return Err(entry.error("components", "must be a JSON object"));
            }
            Some(found) => found.clone(),
            None => Json::object(),
        };
        let Some(uuid) = uuid else {
            return Err(entry.error(
                "uuid",
                format!(
                    "is missing: entity '{name}' has no uuid, so it needs a name no other entity of the file has"
                ),
            ));
        };
        Ok(Self {
            uuid: parse_link(&uuid)
                .ok_or_else(|| entry.error("uuid", format!("'{uuid}' is not a valid uuid")))?,
            name,
            components,
        })
    }
}

impl SceneFile {
    /// Takes the file with its names already resolved.
    fn read(root: &Json) -> Result<Self> {
        if !root.is_object() {
            bail!("scene root must be a JSON object");
        }
        let version = root.get("schema_version");
        if version.and_then(Json::as_i32) != Some(SCHEMA_VERSION) {
            bail!(
                "scene schema_version must be {SCHEMA_VERSION} (found {}); convert an older scene with python \
                 scripts/content/migrate_scenes.py",
                version.map_or_else(|| "none".to_owned(), Json::to_compact_text)
            );
        }
        read_object(root, "scene", |scene| {
            scene.skip("schema_version");
            let name = scene.get_or("scene_name", "untitled".to_owned())?;
            let required_game_module = read_required_game_module(scene)?;
            if !scene.has("entities") {
                return Err(scene.error("entities", "is required"));
            }
            Ok(Self {
                name,
                required_game_module,
                entities: scene.array("entities", SceneEntry::read)?,
            })
        })
    }

    fn check(&self, source: &World) -> Result<()> {
        let mut seen = BTreeSet::new();
        let mut runtime_only = source.component_types();
        runtime_only.retain(|info| info.runtime_only);
        for entry in &self.entities {
            if !seen.insert(entry.uuid) {
                bail!("duplicate entity uuid '{}' in scene", entry.uuid);
            }
            entry.check_instance_root(source)?;
            let runtime_only = runtime_only
                .iter()
                .find(|info| entry.components.contains(info.name));
            if let Some(info) = runtime_only {
                bail!(
                    "entity {} holds the runtime-only component {}, which the engine makes while the game runs and a \
                     scene never holds; run scripts/content/migrate_scenes.py on the scene",
                    entry.uuid,
                    info.name
                );
            }
        }
        Ok(())
    }
}

impl SceneEntry {
    fn check_instance_root(&self, source: &World) -> Result<()> {
        if !self.components.contains("Prefab") {
            return Ok(());
        }
        let own = self
            .components
            .members()
            .iter()
            .filter(|(component, _)| !is_instance_root_component(component));
        for (component, fields) in own {
            if !fields.is_object() || fields.is_empty() {
                bail!(
                    "entity {}: {component} must name the reference fields it sets",
                    self.uuid
                );
            }
            if let Some(key) = fields
                .members()
                .keys()
                .find(|key| !is_link_field(source, component, key))
            {
                bail!(
                    "entity {} is a prefab instance root, so besides Transform, ChildOf and Prefab it holds only \
                     reference fields (links to other entities), not {component}.{key} (change the prefab file)",
                    self.uuid
                );
            }
        }
        Ok(())
    }
}

struct PlacedPrefab {
    root: EntityId,
    scene_references: Json,
}

fn apply_saved_components(world: &mut World, entity: EntityId, components: &Json) -> Result<()> {
    world
        .patch_components_json(entity, components, FieldFilter::Saved)
        .map_err(|error| Error::invalid(error.message))
}

fn spawn_entry(
    world: &mut World,
    entry: &SceneEntry,
    placed: &mut Vec<PlacedPrefab>,
) -> Result<()> {
    let created = world
        .spawn_with_uuid(&entry.name, entry.uuid)
        .ok_or_else(|| Error::invalid(format!("uuid {} is already used", entry.uuid)))?;
    let mut components = entry.components.clone();
    if components.contains("Prefab") {
        placed.push(PlacedPrefab {
            root: created,
            scene_references: take_scene_references(&mut components),
        });
    }
    apply_saved_components(world, created, &components)?;
    if let Some(prefab) = world.get_mut::<Prefab>(created) {
        prefab.placement = crate::prefab::PlacementOverrides::read(&components["Transform"]);
    }
    Ok(())
}

/// Returns what is missing. An instance whose prefab cannot be placed stays as its bare root: the scene file keeps its
/// entry, so it is whole again once the prefab is, and the rest of the scene opens.
fn expand_placed_prefabs(world: &mut World, placed: &[PlacedPrefab]) -> Vec<String> {
    let mut expand = |placed: &PlacedPrefab| {
        let problem = world
            .expand_prefab_instance(placed.root, &placed.scene_references)
            .err()?;
        Some(format!(
            "entity '{}' ({}) is in the scene without what its prefab holds: {problem}",
            world.name_of(placed.root),
            world.entities().expect_uuid(placed.root)
        ))
    };
    placed.iter().filter_map(&mut expand).collect()
}

fn spawn_entries(
    world: &mut World,
    entries: &[SceneEntry],
    after: &InstanceEdits,
) -> Result<Vec<String>> {
    let mut placed = Vec::new();
    entries
        .iter()
        .try_for_each(|entry| spawn_entry(world, entry, &mut placed))?;
    let missing = expand_placed_prefabs(world, &placed);
    after(world)?;
    Ok(missing)
}

fn check_hierarchy(world: &World) -> Result<()> {
    for (entity, child_of) in world.query::<(EntityId, &ChildOf)>() {
        let Some(parent) = child_of.parent else {
            continue;
        };
        // A parent that is not there gets a warning only.
        if world.find_root_only(entity).is_some()
            || world.entities().find_by_uuid(parent.id).is_some()
        {
            world
                .check_own_parent(entity)
                .context(format!("entity {}", world.entities().expect_uuid(entity)))?;
        }
    }
    Ok(())
}

fn warn_about_missing_parents(world: &World) {
    for (entity, child_of) in world.query::<(EntityId, &ChildOf)>() {
        if let Some(parent) = child_of.parent
            && world.entities().resolve(&parent).is_none()
        {
            let parent = parent.id;
            warn!(
                "Entity {} has ChildOf parent {parent} but no entity has that Uuid; it is not parented",
                world.entities().expect_uuid(entity)
            );
        }
    }
}

/// Changes that a scene gets right after its prefabs are placed.
pub type InstanceEdits<'a> = dyn Fn(&mut World) -> Result<()> + 'a;

fn staging_world(world: &World) -> World {
    let mut staging = World::new(world.entities().seed());
    world.register_components_in(&mut staging);
    staging.prefabs = world.prefabs.clone();
    staging
}

/// Leaves the world as it was when the scene does not load.
pub fn load_scene(world: &mut World, file: &Json) -> Result<()> {
    load_scene_with(world, file, &|_| Ok(()))
}

pub fn load_scene_with(world: &mut World, file: &Json, edits: &InstanceEdits) -> Result<()> {
    let mut root = file.clone();
    resolve_file_names(world, &mut root, "")?;
    let file = SceneFile::read(&root)?;

    let mut staging = staging_world(world);
    file.check(&staging)?;
    spawn_entries(&mut staging, &file.entities, edits)?;
    check_hierarchy(&staging)?;
    if let Err(errors) = staging.check_all_rules() {
        bail!("scene entities break component rules:\n{errors}");
    }

    world.clear();
    world.scene_name.clone_from(&file.name);
    world
        .required_game_module
        .clone_from(&file.required_game_module);
    world.prefabs = staging.prefabs;
    for problem in spawn_entries(world, &file.entities, edits)? {
        error!("Scene '{}': {problem}", file.name);
    }
    warn_about_missing_parents(world);
    world.sync_transforms();
    Ok(())
}

fn instance_members(world: &World) -> BTreeSet<Uuid> {
    world
        .query::<(EntityId, &Prefab)>()
        .into_iter()
        .flat_map(|(root, _)| world.prefab_instance_members(root))
        .collect()
}

/// What an instance's prefab says about its root.
fn prefab_root_components(world: &World, root: EntityId) -> Json {
    let template = world
        .get::<Prefab>(root)
        .and_then(|marker| world.prefabs.find(&marker.path));
    let uuid = world.entities().expect_uuid(root);
    template.map_or_else(Json::object, |template| {
        template
            .instance_entities(world, uuid)
            .swap_remove(0)
            .components
    })
}

pub fn scene_to_json(world: &World) -> Json {
    let from_prefabs = instance_members(world);
    let mut entries: Vec<_> = world
        .entities()
        .all()
        .into_iter()
        .filter(|&entity| !world.is_spawned_at_runtime(entity))
        .filter_map(|entity| Some((world.entities().uuid(entity)?, entity)))
        .filter(|(uuid, _)| !from_prefabs.contains(uuid))
        .collect();
    entries.sort_unstable();
    let entities = entries
        .into_iter()
        .map(|(_, entity)| make_scene_entry(world, entity))
        .collect();
    let mut root = json_object! {
        "schema_version": SCHEMA_VERSION, "scene_name": &world.scene_name, "entities": Json::Array(entities),
    };
    if let Some(module) = &world.required_game_module {
        root.set("required_game_module", module);
    }
    to_file_form(world, &mut root, "");
    root
}

/// What a scene file holds about the entity, with every field and with links as UUIDs.
pub(crate) fn make_scene_entry(world: &World, entity: EntityId) -> Json {
    let mut entry = world.entity_to_json(entity, FieldFilter::Saved);
    let mut components = scene_components_of(world, entity, &entry["components"]);
    clear_runtime_links(world, &mut components);
    entry.set("components", components);
    entry
}

/// Of a prefab instance's root, only where it is and the links that differ from the prefab's.
pub(crate) fn scene_components_of(world: &World, entity: EntityId, serialized: &Json) -> Json {
    let Some(prefab) = world.get::<Prefab>(entity) else {
        return serialized.clone();
    };
    let from_prefab = prefab_root_components(world, entity);
    let is_unset = |value: &Json| match value {
        Json::Array(_) | Json::Object(_) => value.is_empty(),
        _ => value.as_str() == Some(NIL_TEXT),
    };
    let mut kept = Json::object();
    for (component, fields) in serialized.members() {
        if is_instance_root_component(component) {
            let mut fields = fields.clone();
            if component == "Transform" {
                prefab.placement.keep_explicit(&mut fields);
            }
            kept.set(component, fields);
            continue;
        }
        let prefab_fields = &from_prefab[component];
        for (key, value) in fields
            .members()
            .iter()
            .filter(|(key, _)| is_link_field(world, component, key))
        {
            let same = prefab_fields
                .get(key)
                .map_or_else(|| is_unset(value), |prefab| prefab == value);
            if !same {
                kept.entry_object(component).set(key, value.clone());
            }
        }
    }
    kept
}
