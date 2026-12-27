//! Scene files: how a world is written, read, and changed while it runs when its file changes.

mod difference;
pub mod edits;
mod file_form;
mod reload;

use std::collections::BTreeSet;

pub use difference::apply_world_difference;
pub use file_form::{clear_runtime_links, drop_default_fields, resolve_file_names, to_file_form};
pub use reload::hot_reload_scene;

use crate::components::ChildOf;
use crate::entity::EntityId;
use crate::links::{is_link_field, parse_link};
use crate::prefab::{Prefab, is_instance_root_component, take_scene_references};
use crate::world::World;
use log::{error, warn};
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::reader::JsonObjectReader;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_core::{bail, json_object};
use plana_platform::files::Files;

pub const SCHEMA_VERSION: i32 = 5;

struct SceneEntry {
    uuid: Uuid,
    name: String,
    components: Json,
}

struct SceneFile {
    name: String,
    required_game_module: String,
    entities: Vec<SceneEntry>,
}

impl SceneEntry {
    fn read(entry: &mut JsonObjectReader) -> Self {
        let mut uuid = String::new();
        let mut name = String::new();
        let mut components = Json::object();
        if entry.has("Tag") {
            entry.fail(
                "Tag",
                "is now the Tag component; run scripts/content/migrate_scenes.py on the scene",
            );
        }
        entry.read("Uuid", &mut uuid);
        entry.read("Name", &mut name);
        match entry.find("Components") {
            Some(found) if !found.is_object() => entry.fail("Components", "must be a JSON object"),
            Some(found) => components = found.clone(),
            None => {}
        }
        let parsed = parse_link(&uuid);
        if parsed.is_none() {
            let problem = if entry.has("Uuid") {
                format!("'{uuid}' is not a valid uuid")
            } else {
                format!(
                    "is missing: entity '{name}' has no uuid, so it needs a name no other entity of the file has"
                )
            };
            entry.fail("Uuid", problem);
        }
        Self {
            uuid: parsed.unwrap_or_default(),
            name,
            components,
        }
    }
}

impl SceneFile {
    /// Takes the file with its names already resolved.
    fn read(root: &Json) -> Result<Self> {
        if !root.is_object() {
            bail!("scene root must be a JSON object");
        }
        let version = root.find("SchemaVersion");
        if version.and_then(Json::as_i32) != Some(SCHEMA_VERSION) {
            bail!(
                "scene SchemaVersion must be {SCHEMA_VERSION} (found {}); convert an older scene with python \
                 scripts/content/migrate_scenes.py",
                version.map_or_else(|| "none".to_owned(), Json::to_compact_text)
            );
        }
        let mut file = Self {
            name: "untitled".to_owned(),
            required_game_module: String::new(),
            entities: Vec::new(),
        };
        let mut reader = JsonObjectReader::new(root, "scene");
        reader.skip("SchemaVersion");
        reader.read("SceneName", &mut file.name);
        reader.read("RequiredGameModule", &mut file.required_game_module);
        if !reader.has("Entities") {
            reader.fail("Entities", "is required");
        }
        reader.read_array("Entities", |entry| {
            file.entities.push(SceneEntry::read(entry));
        });
        reader.finish()?;
        Ok(file)
    }

    fn check(&self, source: &World) -> Result<()> {
        let mut seen = BTreeSet::new();
        for entry in &self.entities {
            if !seen.insert(entry.uuid) {
                bail!("duplicate entity uuid '{}' in scene", entry.uuid);
            }
            entry.check_instance_root(source)?;
            let runtime_only = source
                .component_types()
                .into_iter()
                .find(|info| info.runtime_only && entry.components.contains(info.name));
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
        .unwrap_or_default();
    let mut components = entry.components.clone();
    if components.contains("Prefab") {
        placed.push(PlacedPrefab {
            root: created,
            scene_references: take_scene_references(&mut components),
        });
    }
    apply_saved_components(world, created, &components)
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
            world.entities().uuid(placed.root).unwrap_or_default()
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
    for (entity, child_of) in world
        .query::<(EntityId, &ChildOf)>()
        .into_iter()
        .filter(|(_, child_of)| child_of.parent.is_set())
    {
        let uuid = world.entities().uuid(entity).unwrap_or_default();
        if let Some(root_only) = world.find_root_only(entity) {
            bail!(
                "entity {uuid} has ChildOf but its {root_only} component only works on an entity without a parent"
            );
        }
        if world.entities().find_by_uuid(child_of.parent.id).is_some() {
            world
                .check_parent(entity, child_of.parent.id)
                .context(format!("entity {uuid}"))?;
        }
    }
    Ok(())
}

fn warn_about_missing_parents(world: &World) {
    for (entity, child_of) in world.query::<(EntityId, &ChildOf)>() {
        let parent = child_of.parent.id;
        if parent.is_valid() && world.entities().find_by_uuid(parent).is_none() {
            warn!(
                "Entity {} has ChildOf parent {parent} but no entity has that Uuid; it is not parented",
                world.entities().uuid(entity).unwrap_or_default()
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
    let errors = staging.find_all_rule_errors();
    if !errors.is_empty() {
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

pub fn load_scene_file(world: &mut World, files: &dyn Files, path: &str) -> Result<()> {
    load_scene(world, &files.read_json(path).context("scene")?)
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
    let uuid = world.entities().uuid(root).unwrap_or_default();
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
        "SchemaVersion": SCHEMA_VERSION, "SceneName": &world.scene_name, "Entities": Json::Array(entities),
    };
    if !world.required_game_module.is_empty() {
        root.set("RequiredGameModule", &world.required_game_module);
    }
    to_file_form(world, &mut root, "");
    root
}

/// What a scene file holds about the entity, with every field and with links as UUIDs.
pub fn make_scene_entry(world: &World, entity: EntityId) -> Json {
    let mut entry = world.entity_to_json(entity, FieldFilter::Saved);
    let mut components = scene_components_of(world, entity, entry.get("Components"));
    clear_runtime_links(world, &mut components);
    entry.set("Components", components);
    entry
}

/// Of a prefab instance's root, only where it is and the links that differ from the prefab's.
pub fn scene_components_of(world: &World, entity: EntityId, serialized: &Json) -> Json {
    if !world.has::<Prefab>(entity) {
        return serialized.clone();
    }
    let from_prefab = prefab_root_components(world, entity);
    let unset_link = Uuid::default().to_string();
    let is_unset = |value: &Json| match value {
        Json::Array(_) | Json::Object(_) => value.is_empty(),
        _ => value.as_str() == Some(&unset_link),
    };
    let mut kept = Json::object();
    for (component, fields) in serialized.members() {
        if is_instance_root_component(component) {
            kept.set(component, fields.clone());
            continue;
        }
        let prefab_fields = from_prefab.get(component);
        for (key, value) in fields
            .members()
            .iter()
            .filter(|(key, _)| is_link_field(world, component, key))
        {
            let same = prefab_fields
                .find(key)
                .map_or_else(|| is_unset(value), |prefab| prefab == value);
            if !same {
                kept.entry_object(component).set(key, value.clone());
            }
        }
    }
    kept
}
