use std::collections::BTreeMap;

use super::variant::{FileReader, WholePrefab, fill_in_base};
use crate::links::{change_links, parse_link};
use crate::scene::{SCHEMA_VERSION, read_required_game_module};
use crate::world::{MAX_PARENT_DEPTH, World};
use plana_core::asset_path::{PrefabPath, check_form};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::hash::hash_string64;
use plana_core::json::Json;
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_platform::files::Files;

#[derive(Clone, Debug)]
pub struct PrefabEntity {
    pub uuid: Uuid,
    /// `None` for the root.
    pub parent: Option<Uuid>,
    pub name: String,
    pub components: Json,
}

/// A prefab file that was read and checked.
#[derive(Clone, Debug)]
pub struct PrefabTemplate {
    pub path: PrefabPath,
    pub required_game_module: Option<String>,
    /// The root first, and every parent before its children.
    pub entities: Vec<PrefabEntity>,
    /// The prefabs a variant is made from, the nearest first; empty for a prefab of its own.
    pub bases: Vec<PrefabPath>,
    /// Levels of descendants below the root.
    pub height: u32,
    pub content_hash: u64,
}

impl PrefabEntity {
    pub(super) fn describe(&self) -> String {
        if self.name.is_empty() {
            return format!("entity {}", self.uuid);
        }
        format!("entity '{}' ({})", self.name, self.uuid)
    }

    fn read(entry: &JsonObjectReader) -> Result<Self> {
        let uuid: String = entry.required("Uuid")?;
        let name = entry.get_or_default("Name")?;
        let components = match entry.find("Components") {
            Some(found) if !found.is_object() => {
                return Err(entry.error("Components", "must be an object"));
            }
            Some(found) => found.clone(),
            None => Json::object(),
        };
        let uuid = parse_link(&uuid).ok_or_else(|| {
            entry.error(
                "Uuid",
                "must be a valid uuid (every prefab entity keeps its own fixed uuid)",
            )
        })?;
        Ok(Self {
            uuid,
            parent: Uuid::parse(components["ChildOf"].str_or("Parent", "")),
            name,
            components,
        })
    }

    fn check_components(&self, source: &World) -> Result<()> {
        if self.components.contains("Prefab") {
            bail!(
                "{} holds a Prefab component; prefabs do not nest yet, put the parts in this prefab instead",
                self.describe()
            );
        }
        source
            .check_components_json(None, &self.components, FieldFilter::Saved)
            .map_err(|error| Error::invalid(format!("{}: {error}", self.describe())))
    }
}

impl PrefabTemplate {
    pub fn read_json(
        source: &World,
        files: &dyn Files,
        path: &PrefabPath,
        file: &Json,
    ) -> Result<Self> {
        Self::read_with(source, &|path| files.read_json(path.as_str()), path, file)
    }

    pub(super) fn read_with(
        source: &World,
        read: FileReader,
        path: &PrefabPath,
        file: &Json,
    ) -> Result<Self> {
        Self::check(source, path, fill_in_base(source, read, path, file)?)
    }

    pub fn read_file(source: &World, files: &dyn Files, path: &PrefabPath) -> Result<Self> {
        check_form::<plana_core::asset_path::Prefab>(path.as_str())?;
        let root = files.read_json(path.as_str()).map_err(|error| {
            if error.code != ErrorCode::NotFound {
                return error.context("prefab");
            }
            let message = format!(
                "prefab '{}' not found (engine:// is the engine's content/ folder, game:// the game's content/ folder)",
                path.as_str()
            );
            Error::new(ErrorCode::NotFound, message)
        })?;
        Self::read_json(source, files, path, &root).context(format!("prefab '{}'", path.as_str()))
    }

    pub(super) fn check(source: &World, path: &PrefabPath, whole: WholePrefab) -> Result<Self> {
        let PrefabFile {
            required_game_module,
            mut entities,
            ..
        } = read_prefab_file(&whole.document)?;
        entities
            .iter()
            .try_for_each(|entity| entity.check_components(source))?;
        let height = check_parents(&entities)?;
        check_rules_and_links(source, &mut entities)?;
        Ok(Self {
            path: path.clone(),
            required_game_module,
            entities: sort_parents_first(entities),
            bases: whole.bases,
            height,
            content_hash: hash_string64(&whole.document.to_canonical_text()),
        })
    }

    /// Never empty: a file without entities is refused.
    pub fn root(&self) -> &PrefabEntity {
        &self.entities[0]
    }
}

struct PrefabFile {
    schema_version: i32,
    required_game_module: Option<String>,
    entities: Vec<PrefabEntity>,
}

fn read_prefab_file(document: &Json) -> Result<PrefabFile> {
    let file = read_object(document, "prefab", |root| {
        let schema_version = root.required("SchemaVersion")?;
        root.get::<String>("SceneName")?;
        let required_game_module = read_required_game_module(root)?;
        if !root.has("Entities") {
            return Err(root.error("Entities", "is required"));
        }
        Ok(PrefabFile {
            schema_version,
            required_game_module,
            entities: root.array("Entities", PrefabEntity::read)?,
        })
    })?;
    if file.schema_version != SCHEMA_VERSION {
        bail!(
            "SchemaVersion must be {SCHEMA_VERSION} (prefabs use the scene file format; convert with python \
             scripts/content/migrate_scenes.py)"
        );
    }
    if file.entities.is_empty() {
        bail!("a prefab needs at least one entity");
    }
    Ok(file)
}

/// Returns how many levels of descendants the root has.
fn check_parents(entities: &[PrefabEntity]) -> Result<u32> {
    let mut parent_of = BTreeMap::new();
    for entity in entities {
        if parent_of.insert(entity.uuid, entity.parent).is_some() {
            bail!("uuid {} is used by two entities", entity.uuid);
        }
    }
    let mut root: Option<&PrefabEntity> = None;
    for entity in entities {
        match (entity.parent, root) {
            (None, None) => root = Some(entity),
            (None, Some(root)) => bail!(
                "{} and {} both have no ChildOf parent; a prefab has exactly one root and every other entity names \
                 its parent",
                root.describe(),
                entity.describe()
            ),
            (Some(parent), _) if !parent_of.contains_key(&parent) => {
                bail!(
                    "{} has ChildOf parent {parent}, which is not an entity of this prefab",
                    entity.describe()
                )
            }
            _ => {}
        }
    }
    let mut height = 0;
    for entity in entities {
        let mut depth = 0;
        let mut current = entity.parent;
        while let Some(parent) = current {
            depth += 1;
            if depth > MAX_PARENT_DEPTH {
                bail!(
                    "{}: parent chain is longer than {MAX_PARENT_DEPTH} or has a cycle",
                    entity.describe()
                );
            }
            current = parent_of[&parent];
        }
        height = height.max(depth);
    }
    Ok(height)
}

fn check_rules_and_links(source: &World, entities: &mut [PrefabEntity]) -> Result<()> {
    let uuids: Vec<_> = entities.iter().map(|entity| entity.uuid).collect();
    for entity in entities {
        if let (Some(root_only), Some(_)) =
            (source.find_root_only_in(&entity.components), entity.parent)
        {
            bail!(
                "{} has a parent but its {root_only} component only works on the prefab's root",
                entity.describe()
            );
        }
        source
            .check_rules_after(None, &entity.components, &[])
            .context(entity.describe())?;
        let mut outside = None;
        change_links(source, &mut entity.components, |component, label, text| {
            let linked = parse_link(text).filter(|linked| !uuids.contains(linked));
            if let (Some(linked), None) = (linked, &outside) {
                outside = Some(format!("{component}.{label} names {linked}"));
            }
            None
        });
        if let Some(outside) = outside {
            bail!(
                "{}: {outside}, which is not an entity of this prefab (a prefab links only its own entities)",
                entity.describe()
            );
        }
    }
    Ok(())
}

fn sort_parents_first(entities: Vec<PrefabEntity>) -> Vec<PrefabEntity> {
    let (mut sorted, mut waiting): (Vec<_>, Vec<_>) = entities
        .into_iter()
        .partition(|entity| entity.parent.is_none());
    let mut next = 0;
    while next < sorted.len() {
        let parent = Some(sorted[next].uuid);
        let (children, others) = waiting
            .into_iter()
            .partition::<Vec<_>, _>(|entity| entity.parent == parent);
        sorted.extend(children);
        waiting = others;
        next += 1;
    }
    sorted
}
