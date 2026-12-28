//! Variants: prefab files that name a base prefab and hold only what differs from it.

use std::collections::{BTreeMap, BTreeSet};

use super::{PrefabTemplate, list_prefab_paths};
use crate::links::{
    change_links, find_component_changes, parent_of_entry, parse_link, uuid_of_entry,
};
use crate::scene::{
    SCHEMA_VERSION, drop_default_fields, read_required_game_module, required_game_module_of,
    resolve_file_names, to_file_form,
};
use crate::world::World;
use plana_core::asset_path::PrefabPath;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::uuid::Uuid;

const BASE_PREFAB: &str = "base_prefab";

pub(super) type FileReader<'a> = &'a dyn Fn(&PrefabPath) -> Result<Json>;

/// A prefab file with its links resolved to UUIDs and, for a variant, everything of its base prefab filled in.
pub(super) struct WholePrefab {
    pub document: Json,
    /// The nearest first.
    pub bases: Vec<PrefabPath>,
}

struct VariantEntity {
    uuid: Option<String>,
    name: Option<String>,
    components: Json,
    removed_components: Vec<String>,
}

struct VariantFile {
    schema_version: i32,
    base: PrefabPath,
    scene_name: String,
    required_game_module: Option<String>,
    entities: Vec<VariantEntity>,
    removed_entities: Vec<String>,
}

pub fn is_variant_file(file: &Json) -> bool {
    file.contains(BASE_PREFAB)
}

pub fn make_empty_variant(base: &PrefabPath) -> Json {
    json_object! { "schema_version": SCHEMA_VERSION, "base_prefab": base.as_str(), "entities": Json::array() }
}

impl VariantEntity {
    fn read(entry: &JsonObjectReader) -> Result<Self> {
        let given = |text: &String| !text.is_empty();
        let entity = Self {
            uuid: entry.get("uuid")?.filter(given),
            name: entry.get("name")?.filter(given),
            components: entry
                .find("components")
                .cloned()
                .unwrap_or_else(Json::object),
            removed_components: entry.get_or_default("removed_components")?,
        };
        if !entity.components.is_object() {
            return Err(entry.error("components", "must be an object"));
        }
        if entity.uuid.is_none() && entity.name.is_none() {
            return Err(entry.error(
                "name",
                "is missing: an entry names the entity of the base prefab that it changes",
            ));
        }
        Ok(entity)
    }
}

impl VariantFile {
    fn read(file: &Json) -> Result<Self> {
        read_object(file, "prefab", |root| {
            let schema_version = root.required("schema_version")?;
            let base = root.required(BASE_PREFAB)?;
            let scene_name = root.get_or_default("scene_name")?;
            let required_game_module = read_required_game_module(root)?;
            if !root.has("entities") {
                return Err(root.error("entities", "is required"));
            }
            Ok(Self {
                schema_version,
                base,
                scene_name,
                required_game_module,
                entities: root.array("entities", VariantEntity::read)?,
                removed_entities: root.get_or_default("removed_entities")?,
            })
        })
    }
}

fn entries(document: &Json) -> &[Json] {
    document["entities"].elements()
}

/// The entities of a whole prefab, found by UUID or by a name that only one of them has.
struct EntityLookup<'a> {
    by_uuid: BTreeMap<Uuid, &'a Json>,
    /// `None` for a name that more than one has.
    by_name: BTreeMap<&'a str, Option<Uuid>>,
    names: String,
}

impl<'a> EntityLookup<'a> {
    fn new(entities: &'a [Json]) -> Self {
        let mut by_uuid = BTreeMap::new();
        let mut by_name = BTreeMap::new();
        for entry in entities {
            let uuid = uuid_of_entry(entry);
            if let Some(uuid) = uuid {
                by_uuid.entry(uuid).or_insert(entry);
            }
            by_name
                .entry(entry.str_or("name", ""))
                .and_modify(|known| *known = None)
                .or_insert(uuid);
        }
        let names: Vec<_> = entities
            .iter()
            .map(|entry| format!("'{}'", entry.str_or("name", "")))
            .collect();
        Self {
            by_uuid,
            by_name,
            names: names.join(", "),
        }
    }
    fn find(&self, uuid: Uuid) -> Option<&'a Json> {
        self.by_uuid.get(&uuid).copied()
    }
    fn find_by_name(&self, name: &str) -> Option<Uuid> {
        self.by_name.get(name).copied().flatten()
    }
    fn find_by_name_or_uuid(&self, text: &str) -> Option<Uuid> {
        Uuid::parse(text)
            .filter(|uuid| self.by_uuid.contains_key(uuid))
            .or_else(|| self.find_by_name(text))
    }
}

/// A field is replaced as a whole, also a list or an object, as `entity_patch` does.
fn change_entity(entry: &mut Json, change: &VariantEntity) -> Result<()> {
    if let Some(name) = &change.name {
        entry.set("name", name);
    }
    let name = entry.str_or("name", "").to_owned();
    let components = &mut entry["components"];
    if !components.is_object() {
        *components = Json::object();
    }
    for removed in &change.removed_components {
        if !components.contains(removed) {
            bail!(
                "entity '{name}': removed_components lists {removed}, which the base prefab's entity does not have"
            );
        }
        components.remove(removed);
    }
    for (component, fields) in change.components.members() {
        match components.get_mut(component) {
            Some(stored) if stored.is_object() && fields.is_object() => {
                fields
                    .members()
                    .iter()
                    .for_each(|(key, value)| stored.set(key, value.clone()));
            }
            _ => components.set(component, fields.clone()),
        }
    }
    Ok(())
}

fn make_added_entity(
    added: &VariantEntity,
    base: &EntityLookup,
    base_path: &PrefabPath,
) -> Result<Json> {
    if !added.components.contains("ChildOf") || !added.removed_components.is_empty() {
        bail!(
            "entity '{}' matches no single entity of the base prefab '{}' (it has {}); to change one, use its name, or \
             its uuid when names repeat; a new part needs a ChildOf parent",
            added
                .name
                .as_ref()
                .or(added.uuid.as_ref())
                .map_or("", String::as_str),
            base_path.as_str(),
            base.names
        );
    }
    let mut entry = json_object! { "name": added.name.as_deref().unwrap_or_default(), "components": added.components.clone() };
    if let Some(uuid) = &added.uuid {
        entry.set("uuid", uuid);
    }
    Ok(entry)
}

fn find_removed_entities(variant: &VariantFile, base: &EntityLookup) -> Result<BTreeSet<Uuid>> {
    let find = |text: &String| {
        let found = base.find_by_name_or_uuid(text);
        let Some((uuid, entry)) = found.and_then(|uuid| Some((uuid, base.find(uuid)?))) else {
            bail!(
                "removed_entities lists '{text}', which is no single entity of the base prefab '{}' (it has {})",
                variant.base.as_str(),
                base.names
            );
        };
        if parent_of_entry(entry).is_none() {
            bail!("removed_entities lists '{text}', the root of the base prefab, which stays");
        }
        Ok(uuid)
    };
    variant.removed_entities.iter().map(find).collect()
}

fn apply_variant(source: &World, base: &Json, variant: &VariantFile) -> Result<Json> {
    let lookup = EntityLookup::new(entries(base));
    let mut whole_entries = entries(base).to_vec();
    let mut changed = BTreeSet::new();
    for change in &variant.entities {
        let uuid = match (&change.uuid, &change.name) {
            (Some(uuid), _) => Uuid::parse(uuid),
            (None, Some(name)) => lookup.find_by_name(name),
            (None, None) => None,
        };
        let known = |entry: &&mut Json| uuid.is_some() && uuid_of_entry(entry) == uuid;
        match whole_entries.iter_mut().find(known) {
            Some(entry) => {
                if !changed.insert(uuid) {
                    bail!(
                        "two entries change the entity '{}'; put them in one",
                        entry.str_or("name", "")
                    );
                }
                change_entity(entry, change)?;
            }
            None => whole_entries.push(make_added_entity(change, &lookup, &variant.base)?),
        }
    }
    let mut whole = json_object! { "schema_version": variant.schema_version, "entities": Json::Array(whole_entries) };
    if !variant.scene_name.is_empty() {
        whole.set("scene_name", &variant.scene_name);
    }
    let own_module = variant.required_game_module.as_deref();
    if let Some(module) = own_module.or_else(|| required_game_module_of(base)) {
        whole.set("required_game_module", module);
    }
    resolve_file_names(source, &mut whole, "")?;
    erase_entities(&mut whole, find_removed_entities(variant, &lookup)?);
    Ok(whole)
}

/// Erases the entities and everything under them.
pub(crate) fn erase_entities(document: &mut Json, mut erased: BTreeSet<Uuid>) {
    let Some(Json::Array(entities)) = document.get_mut("entities") else {
        return;
    };
    loop {
        let is_erased = |uuid: Option<Uuid>| uuid.is_some_and(|uuid| erased.contains(&uuid));
        let goes_too =
            |entry: &&Json| is_erased(parent_of_entry(entry)) && !is_erased(uuid_of_entry(entry));
        let more: Vec<_> = entities
            .iter()
            .filter(goes_too)
            .filter_map(uuid_of_entry)
            .collect();
        if more.is_empty() {
            break;
        }
        erased.extend(more);
    }
    entities.retain(|entry| !uuid_of_entry(entry).is_some_and(|uuid| erased.contains(&uuid)));
}

pub(super) fn fill_in_base(
    source: &World,
    read: FileReader,
    path: &PrefabPath,
    file: &Json,
) -> Result<WholePrefab> {
    fill_in(source, read, file, vec![path.clone()])
}

fn fill_in(
    source: &World,
    read: FileReader,
    file: &Json,
    mut variants: Vec<PrefabPath>,
) -> Result<WholePrefab> {
    if !is_variant_file(file) {
        let mut document = file.clone();
        resolve_file_names(source, &mut document, "")?;
        return Ok(WholePrefab {
            document,
            bases: Vec::new(),
        });
    }
    let variant = VariantFile::read(file)?;
    let context = format!("{BASE_PREFAB} '{}'", variant.base.as_str());
    if variants.contains(&variant.base) {
        bail!("{context} leads back to the prefab itself");
    }
    let base_file =
        read(&variant.base).map_err(|error| Error::invalid(format!("{context}: {error}")))?;
    variants.push(variant.base.clone());
    let base = fill_in(source, read, &base_file, variants).context(&context)?;
    let document = apply_variant(source, &base.document, &variant);
    let mut bases = vec![variant.base.clone()];
    bases.extend(base.bases.iter().cloned());
    // Alone the base must read too: a mistake in it is reported as the base's, not as the variant's.
    PrefabTemplate::check(source, &variant.base, base).context(context)?;
    Ok(WholePrefab {
        document: document?,
        bases,
    })
}

pub fn list_base_prefabs(files: &dyn Files, path: &PrefabPath) -> Vec<PrefabPath> {
    let mut bases = Vec::new();
    let mut next = path.clone();
    while let Some(file) = files.read_json(next.as_str()).ok().filter(is_variant_file) {
        next = PrefabPath::from_text(file.str_or(BASE_PREFAB, ""));
        if next == *path || bases.contains(&next) {
            break;
        }
        bases.push(next.clone());
    }
    bases
}

/// The file with everything of its base prefabs filled in.
pub fn read_whole_prefab(
    source: &World,
    files: &dyn Files,
    path: &PrefabPath,
    file: &Json,
) -> Result<Json> {
    Ok(fill_in_base(source, &|path| files.read_json(path.as_str()), path, file)?.document)
}

/// What a variant file writes: only what differs from the base, entities by name where the name is enough.
struct VariantWriter<'a> {
    source: &'a World,
    base_entries: &'a [Json],
    whole_entries: &'a [Json],
    base: EntityLookup<'a>,
    whole: EntityLookup<'a>,
}

impl VariantWriter<'_> {
    fn write_entities(&self) -> Vec<Json> {
        let write = |entry: &Json| {
            let mut written = match uuid_of_entry(entry).and_then(|uuid| self.base.find(uuid)) {
                Some(base) => self.write_change(base, entry)?,
                None => self.write_added(entry),
            };
            if let Some(components) = written.get_mut("components") {
                self.name_links(components);
            }
            Some(written)
        };
        self.whole_entries.iter().filter_map(write).collect()
    }

    fn write_removed_entities(&self) -> Vec<String> {
        let is_gone = |uuid: Option<Uuid>| uuid.is_some_and(|uuid| self.whole.find(uuid).is_none());
        let removed = self
            .base_entries
            .iter()
            .filter(|entry| is_gone(uuid_of_entry(entry)) && !is_gone(parent_of_entry(entry)));
        removed
            .map(|entry| {
                let name = entry.str_or("name", "");
                let by_name =
                    !name.is_empty() && self.base.find_by_name(name) == uuid_of_entry(entry);
                if by_name {
                    name
                } else {
                    entry.str_or("uuid", "")
                }
                .to_owned()
            })
            .collect()
    }

    /// `None` when nothing differs.
    fn write_change(&self, base: &Json, entry: &Json) -> Option<Json> {
        let (changed, removed) =
            find_component_changes(self.source, &base["components"], &entry["components"]);
        let (base_name, name) = (base.str_or("name", ""), entry.str_or("name", ""));
        if changed.is_empty() && removed.is_empty() && name == base_name {
            return None;
        }
        let mut written = json_object! { "name": name };
        if name != base_name || name.is_empty() || self.base.find_by_name(name).is_none() {
            written.set("uuid", entry.str_or("uuid", ""));
        }
        if !changed.is_empty() {
            written.set("components", changed);
        }
        if !removed.is_empty() {
            written.set("removed_components", removed);
        }
        Some(written)
    }

    fn write_added(&self, entry: &Json) -> Json {
        let mut written = entry.clone();
        let name = entry.str_or("name", "");
        let name_is_enough = self.is_unique_name(name)
            && !self.base.by_name.contains_key(name)
            && uuid_of_entry(entry) == Some(Uuid::from_name(name));
        if name_is_enough {
            written.remove("uuid");
        }
        written
    }

    /// Links are read before the removed entities go, so their names count too.
    fn is_unique_name(&self, name: &str) -> bool {
        let Some(uuid) = self.whole.find_by_name(name) else {
            return false;
        };
        let has_same_name_and_goes = |entry: &Json| {
            let base_uuid = uuid_of_entry(entry);
            base_uuid != Some(uuid)
                && entry.str_or("name", "") == name
                && base_uuid.is_none_or(|uuid| self.whole.find(uuid).is_none())
        };
        !name.is_empty()
            && !Uuid::is_written_as(name)
            && !self.base_entries.iter().any(has_same_name_and_goes)
    }

    fn name_links(&self, components: &mut Json) {
        change_links(self.source, components, |_, _, text| {
            let name = self.whole.find(parse_link(text)?)?.str_or("name", "");
            self.is_unique_name(name).then(|| name.to_owned())
        });
    }
}

/// What the file of the prefab `original` holds once it is `whole`: a variant stays a variant.
pub fn make_prefab_file(
    source: &World,
    files: &dyn Files,
    original: &PrefabPath,
    mut whole: Json,
) -> Result<Json> {
    let original_file = files.read_json(original.as_str())?;
    if !is_variant_file(&original_file) {
        to_file_form(source, &mut whole, "");
        return Ok(whole);
    }
    let base_path = PrefabPath::from_text(original_file.str_or(BASE_PREFAB, ""));
    let base_file = files.read_json(base_path.as_str()).context(BASE_PREFAB)?;
    let mut base = read_whole_prefab(source, files, &base_path, &base_file).context(BASE_PREFAB)?;
    // With the defaults gone on both sides, a field missing on one side only is a difference.
    drop_default_fields(source, &mut base);
    drop_default_fields(source, &mut whole);
    let writer = VariantWriter {
        source,
        base_entries: entries(&base),
        whole_entries: entries(&whole),
        base: EntityLookup::new(entries(&base)),
        whole: EntityLookup::new(entries(&whole)),
    };
    let mut file = make_empty_variant(&base_path);
    file.set("entities", writer.write_entities());
    let removed = writer.write_removed_entities();
    if !removed.is_empty() {
        file.set("removed_entities", removed);
    }
    let name = whole.str_or("scene_name", "");
    if !name.is_empty() {
        file.set("scene_name", name);
    }
    let module = required_game_module_of(&whole);
    if let Some(module) = module.filter(|_| module != required_game_module_of(&base)) {
        file.set("required_game_module", module);
    }
    Ok(file)
}

/// Refuses a change of a base prefab that a variant of it could not follow.
pub fn check_variants(
    source: &World,
    files: &dyn Files,
    base: &PrefabPath,
    new_base_file: &Json,
) -> Result<()> {
    let read_now = |path: &PrefabPath| files.read_json(path.as_str());
    let read_after_save = |path: &PrefabPath| {
        if path == base {
            Ok(new_base_file.clone())
        } else {
            read_now(path)
        }
    };
    for path in list_prefab_paths(files) {
        let Some(file) = read_now(&path).ok().filter(is_variant_file) else {
            continue;
        };
        let is_variant_of_base = path != *base
            && PrefabTemplate::read_with(source, &read_now, &path, &file)
                .is_ok_and(|now| now.bases.contains(base));
        if !is_variant_of_base {
            continue;
        }
        PrefabTemplate::read_with(source, &read_after_save, &path, &file)
            .and_then(|after| source.check_instances_can_hold(&path, &after.root().components))
            .map_err(|error| {
                let message = format!(
                    "this change would break the variant '{}'; change that first: {error}",
                    path.as_str()
                );
                Error::new(ErrorCode::Refused, message)
            })?;
    }
    Ok(())
}
