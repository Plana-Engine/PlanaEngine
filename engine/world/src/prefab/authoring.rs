//! What an editor does with prefabs: make one from entities, copy entities, and tell the edits that belong to a
//! prefab's file from the scene's own.

use std::collections::{BTreeMap, BTreeSet};
use std::rc::Rc;

use super::variant::{check_variants, erase_entities, make_prefab_file, read_whole_prefab};
use super::{Prefab, PrefabTemplate, is_instance_root_component};
use crate::components::Name;
use crate::entity::EntityId;
use crate::links::{
    change_links, find_changed_fields, is_link_field, parent_of_entry, parse_link, uuid_of_entry,
};
use crate::scene::edits::{EntityEdits, SceneEditSet};
use crate::scene::{SCHEMA_VERSION, clear_runtime_links, drop_default_fields, scene_components_of};
use crate::world::{MAX_PARENT_DEPTH, World};
use plana_core::asset_path::PrefabPath;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::{NIL_TEXT, Uuid};

type Renamed = BTreeMap<String, String>;

fn change_strings(value: &mut Json, change: &mut impl FnMut(&str) -> Option<String>) {
    match value {
        Json::String(text) => {
            if let Some(changed) = change(text) {
                *text = changed;
            }
        }
        Json::Array(elements) => elements
            .iter_mut()
            .for_each(|element| change_strings(element, change)),
        Json::Object(members) => members
            .values_mut()
            .for_each(|member| change_strings(member, change)),
        _ => {}
    }
}

fn rename_strings(value: &mut Json, renamed: &Renamed) {
    change_strings(value, &mut |text| renamed.get(text).cloned());
}

fn uuid_of(source: &World, entity: EntityId) -> Uuid {
    source.entities().expect_uuid(entity)
}

/// The name a person sees, or the UUID of an entity without one.
fn label_of(source: &World, entity: EntityId) -> String {
    match source.name_of(entity) {
        "" => format!("'{}'", uuid_of(source, entity)),
        name => format!("'{name}'"),
    }
}

pub fn make_local_uuid(entity: Uuid) -> Uuid {
    Uuid::from_name(&format!("prefab-local:{entity}"))
}

pub fn build_prefab_from_entities(source: &World, root: EntityId) -> Result<Json> {
    if !source.entities().is_alive(root) {
        return Err(Error::not_found(
            "the entity to save as a prefab does not exist",
        ));
    }
    let entities = source.with_descendants(&[root]);
    let in_instances: BTreeSet<_> = source
        .query::<(EntityId, &Prefab)>()
        .iter()
        .flat_map(|(root, _)| {
            source
                .prefab_instance_members(root)
                .into_iter()
                .chain(std::iter::once(uuid_of(source, root)))
        })
        .collect();
    let mut renamed = Renamed::new();
    for &entity in &entities {
        let uuid = uuid_of(source, entity);
        if in_instances.contains(&uuid) {
            let message = format!(
                "{} belongs to a prefab instance, and a prefab cannot hold another one yet: unpack the instance first \
                 (prefab_unpack)",
                label_of(source, entity)
            );
            return Err(Error::new(ErrorCode::Unsupported, message));
        }
        renamed.insert(uuid.to_string(), make_local_uuid(uuid).to_string());
    }

    let mut entries = Json::array();
    for &entity in &entities {
        let full = source.entity_to_json(entity, FieldFilter::Saved);
        let mut kept = scene_components_of(source, entity, &full["components"]);
        if entity == root {
            kept.remove("ChildOf");
            // A new instance has the size and direction this one was given; each stands where it is put.
            if let Some(transform) = kept.get_mut("Transform") {
                transform.remove("position");
            }
        }
        let mut outside = None;
        change_strings(&mut kept, &mut |text| {
            let linked = parse_link(text)?;
            let inside = renamed.get(text).cloned();
            if inside.is_none() && outside.is_none() {
                outside = source.entities().find_by_uuid(linked);
            }
            inside
        });
        if let Some(outside) = outside {
            bail!(
                "{} refers to {} outside the selection; a prefab can only link inside itself",
                label_of(source, entity),
                label_of(source, outside)
            );
        }
        let uuid = uuid_of(source, entity).to_string();
        entries.push(json_object! { "uuid": &renamed[&uuid], "name": full.str_or("name", ""), "components": kept });
    }

    let mut prefab = json_object! { "schema_version": SCHEMA_VERSION, "entities": entries };
    if let Some(module) = &source.required_game_module {
        prefab.set("required_game_module", module);
    }
    drop_default_fields(source, &mut prefab);
    Ok(prefab)
}

/// The links, by entity and component, that go to what moved to another UUID.
pub fn find_moved_links(source: &World, moved: &BTreeMap<Uuid, Uuid>) -> Vec<(EntityId, Json)> {
    let mut linking = Vec::new();
    for entity in source.entities().all() {
        if moved.contains_key(&uuid_of(source, entity)) {
            continue;
        }
        let whole = source.entity_to_json(entity, FieldFilter::Editable);
        let before = &whole["components"];
        let mut after = before.clone();
        change_links(source, &mut after, |_, _, text| {
            moved.get(&parse_link(text)?).map(Uuid::to_string)
        });
        let mut changed = Json::object();
        for (component, fields) in after.members() {
            let fields = find_changed_fields(source, component, &before[component], fields);
            if !fields.is_empty() {
                changed.set(component, fields);
            }
        }
        if !changed.is_empty() {
            linking.push((entity, changed));
        }
    }
    linking
}

pub struct InstanceInfo {
    pub root: EntityId,
    pub prefab: PrefabPath,
    /// The entity's UUID in the prefab file; the root of an instance whose prefab is missing has none.
    pub local_uuid: Option<Uuid>,
    pub live_instance_count: usize,
}

/// The instance that the entity is the root or a part of; an entity put under a part belongs to none.
pub fn find_instance_of(source: &World, entity: EntityId) -> Option<InstanceInfo> {
    let mut root = entity;
    let mut depth = 0;
    let marker = loop {
        if let Some(marker) = source.get::<Prefab>(root) {
            break marker;
        }
        if depth == MAX_PARENT_DEPTH {
            return None;
        }
        depth += 1;
        root = source.parent_of(root)?;
    };
    let local_uuid = source.prefabs.find(&marker.path).and_then(|template| {
        let (root, uuid) = (uuid_of(source, root), uuid_of(source, entity));
        let part = template
            .entities
            .iter()
            .find(|part| template.instance_uuid(root, part.uuid) == uuid)?;
        Some(part.uuid)
    });
    if root != entity && local_uuid.is_none() {
        return None;
    }
    let live_instance_count = source
        .query::<&Prefab>()
        .iter()
        .filter(|other| other.path == marker.path)
        .count();
    Some(InstanceInfo {
        root,
        prefab: marker.path.clone(),
        local_uuid,
        live_instance_count,
    })
}

fn find_shared_part(source: &World, entity: EntityId) -> Option<InstanceInfo> {
    find_instance_of(source, entity).filter(|instance| instance.root != entity)
}

pub fn is_instance_part(source: &World, entity: EntityId) -> bool {
    find_shared_part(source, entity).is_some()
}

pub fn record_despawned_with(
    edits: &mut SceneEditSet,
    source: &World,
    entity: EntityId,
    removed: &[EntityId],
) {
    if find_shared_part(source, entity).is_some_and(|instance| removed.contains(&instance.root)) {
        edits.discard_entity_edits(uuid_of(source, entity));
    } else {
        edits.record_despawned(source, entity);
    }
}

pub fn check_part_stays_in_instance(
    source: &World,
    part: EntityId,
    components: &Json,
    removed_components: &[String],
) -> Result<()> {
    let Some(instance) =
        find_shared_part(source, part).filter(|_| !source.is_spawned_at_runtime(part))
    else {
        return Ok(());
    };
    let is_inside = |uuid| {
        let linked = source.entities().find_by_uuid(uuid);
        linked
            .and_then(|linked| find_instance_of(source, linked))
            .is_some_and(|other| other.root == instance.root)
    };
    let needs_parent = "it needs a parent inside the instance";
    let mut problem = removed_components
        .iter()
        .any(|removed| removed == "ChildOf")
        .then(|| needs_parent.to_owned());
    change_links(source, &mut components.clone(), |component, label, text| {
        match parse_link(text) {
            None if component == "ChildOf" => problem = Some(needs_parent.to_owned()),
            Some(linked) if !is_inside(linked) => {
                problem = Some(format!(
                    "its {component}.{label} can only name an entity of the same instance"
                ));
            }
            _ => {}
        }
        None
    });
    let Some(problem) = problem else {
        return Ok(());
    };
    let message = format!(
        "{} is a part of an instance of '{}', which every instance shares: {problem}",
        label_of(source, part),
        instance.prefab.as_str()
    );
    Err(Error::refused(message))
}

/// Refuses to remove a part of an instance that another part still names.
pub fn check_parts_can_go(source: &World, removed: &[EntityId]) -> Result<()> {
    for &part in removed {
        let Some(instance) =
            find_instance_of(source, part).filter(|instance| !removed.contains(&instance.root))
        else {
            continue;
        };
        let part_text = uuid_of(source, part).to_string();
        let parts = source.prefab_instance_members(instance.root);
        let parts = parts
            .into_iter()
            .filter_map(|uuid| source.entities().find_by_uuid(uuid));
        for member in parts
            .chain(std::iter::once(instance.root))
            .filter(|member| !removed.contains(member))
        {
            let mut whole = source.entity_to_json(member, FieldFilter::Saved);
            let mut link = None;
            if let Some(components) = whole.get_mut("components") {
                change_links(source, components, |component, label, text| {
                    if text == part_text {
                        link = Some(format!("{component}.{label}"));
                    }
                    None
                });
            }
            if let Some(link) = link {
                let message = format!(
                    "{} is a part of an instance of '{}', and {link} of its part '{}' still names it; \
                     clear that first",
                    label_of(source, part),
                    instance.prefab.as_str(),
                    whole.str_or("name", "")
                );
                return Err(Error::refused(message));
            }
        }
    }
    Ok(())
}

pub fn copy_entities(source: &World, roots: &[EntityId]) -> Result<Json> {
    let mut listed = BTreeSet::new();
    let mut entities = Json::array();
    for &root in roots {
        if is_instance_part(source, root) {
            let message = "this entity is a part of a prefab instance; duplicate the instance's root, or add the part \
                           to the prefab";
            return Err(Error::new(ErrorCode::Unsupported, message));
        }
        for original in source.with_descendants(&[root]) {
            if !listed.insert(original) {
                bail!(
                    "an entity to duplicate is under another one of them, which copies it already"
                );
            }
            let whole = source.entity_to_json(original, FieldFilter::Saved);
            let mut components = whole["components"].clone();
            if let Some(prefab) = source.get::<Prefab>(original)
                && let Some(transform) = components.get_mut("Transform")
            {
                prefab.placement.keep_explicit(transform);
            }
            entities.push(json_object! {
                "uuid": uuid_of(source, original).to_string(),
                "name": whole.str_or("name", ""),
                "root": original == root,
                "components": components,
            });
        }
    }
    Ok(json_object! { "entities": entities })
}

#[derive(Default)]
pub struct EntityCopies {
    pub roots: Vec<EntityId>,
    pub all: Vec<EntityId>,
}

/// Makes all of the copies, or none.
pub fn paste_entities(
    target: &mut World,
    copied: &Json,
    parent_of_orphans: Option<EntityId>,
) -> Result<EntityCopies> {
    let mut renamed = Renamed::new();
    let mut listed = BTreeSet::new();
    for entity in copied["entities"].elements() {
        let text = entity.str_or("uuid", "");
        let Some(uuid) = Uuid::parse(text).filter(|_| entity["components"].is_object()) else {
            bail!("a copied entity has no uuid or no components");
        };
        if !listed.insert(uuid) {
            bail!("the entity '{text}' is copied twice");
        }
        // A part of an instance that was listed before it has its new UUID already.
        let known_copy = renamed.get(&uuid.to_string());
        let copy = known_copy.and_then(|copy| Uuid::parse(copy));
        let copy = copy.unwrap_or_else(Uuid::new_random);
        renamed.insert(uuid.to_string(), copy.to_string());
        // The copy may write its UUIDs in upper case, and its links in the same way.
        renamed.insert(text.to_owned(), copy.to_string());
        if entity["components"].contains("Prefab") {
            if parent_of_orphans.is_some() {
                let message =
                    "a prefab cannot hold another prefab: paste the parts of the instance instead";
                return Err(Error::refused(message));
            }
            let prefab = PrefabPath::from_text(entity["components"]["Prefab"].str_or("path", ""));
            let template = target
                .load_prefab(&prefab)
                .context("the prefab of a copied instance")?;
            for part in &template.entities[1..] {
                let of = |root| template.instance_uuid(root, part.uuid).to_string();
                renamed.entry(of(uuid)).or_insert_with(|| of(copy));
            }
        }
    }
    if renamed.is_empty() {
        bail!("there are no entities to paste");
    }
    let new_uuids: BTreeSet<_> = renamed.values().cloned().collect();

    let mut copies = EntityCopies::default();
    let mut paste_all = || {
        for entity in copied["entities"].elements() {
            paste_entity(
                target,
                entity,
                &renamed,
                &new_uuids,
                parent_of_orphans,
                &mut copies,
            )?;
        }
        for &copy in &copies.all {
            target
                .check_own_parent(copy)
                .context(format!("'{}'", target.name_of(copy)))?;
        }
        Ok(())
    };
    if let Err(refused) = paste_all() {
        for &copy in copies.all.iter().rev() {
            target.despawn(copy);
        }
        return Err(refused);
    }
    target.sync_transforms();
    Ok(copies)
}

fn paste_entity(
    target: &mut World,
    entity: &Json,
    renamed: &Renamed,
    new_uuids: &BTreeSet<String>,
    parent_of_orphans: Option<EntityId>,
    copies: &mut EntityCopies,
) -> Result<()> {
    let mut components = entity["components"].clone();
    // In this order: a link inside the copy leads to the copy, also when the game spawned the original.
    rename_strings(&mut components, renamed);
    clear_runtime_links(target, &mut components);
    // Copied from another scene, or deleted since.
    let mut parent_is_gone = false;
    change_links(target, &mut components, |component, _, text| {
        let linked = parse_link(text)?;
        if new_uuids.contains(&linked.to_string())
            || target.entities().find_by_uuid(linked).is_some()
        {
            return None;
        }
        parent_is_gone |= component == "ChildOf";
        Some(NIL_TEXT.to_owned())
    });
    let is_root = entity["root"].as_bool().unwrap_or(false);
    if parent_is_gone {
        components.remove("ChildOf");
    }
    if is_root
        && !components.contains("ChildOf")
        && let Some(parent) = parent_of_orphans.and_then(|parent| target.entities().uuid(parent))
    {
        components.set("ChildOf", json_object! { "parent": parent.to_string() });
    }
    let copy = renamed
        .get(entity.str_or("uuid", ""))
        .and_then(|copy| Uuid::parse(copy));
    // The parts under a root go by the root's name, so only the root needs one of its own.
    let name = entity.str_or("name", "");
    let name = if is_root {
        target.make_unique_name(name)
    } else {
        name.to_owned()
    };
    let Some(created) = copy.and_then(|copy| target.spawn_with_uuid(&name, copy)) else {
        bail!("'{}' is copied twice", entity.str_or("uuid", ""));
    };
    copies.all.push(created);
    if is_root {
        copies.roots.push(created);
    }
    let placement = super::PlacementOverrides::read(&components["Transform"]);
    if let Some(path) = components.get("Prefab") {
        let prefab = target.load_prefab(&PrefabPath::from_text(path.str_or("path", "")))?;
        let transform = &prefab.root().components["Transform"];
        for key in ["rotation", "scale"] {
            if !components["Transform"].contains(key)
                && let Some(value) = transform.get(key)
            {
                components.entry_object("Transform").set(key, value.clone());
            }
        }
    }
    target.patch_components_json(created, &components, FieldFilter::Saved)?;
    if let Some(prefab) = target.get_mut::<Prefab>(created) {
        prefab.placement = placement;
    }
    Ok(())
}

pub fn duplicate_entities(target: &mut World, roots: &[EntityId]) -> Result<EntityCopies> {
    let copied = copy_entities(target, roots)?;
    paste_entities(target, &copied, None)
}

/// Where an entity stands in the prefab of its instance.
#[derive(Clone)]
struct Place {
    root: Uuid,
    template: Rc<PrefabTemplate>,
    local: Uuid,
}

impl Place {
    fn is_root(&self) -> bool {
        self.template.root().uuid == self.local
    }
}

type InstanceIndex = BTreeMap<Uuid, Place>;

fn index_instance(
    source: &World,
    files: &dyn Files,
    root: Uuid,
    prefab: &PrefabPath,
    index: &mut InstanceIndex,
) {
    let template = match source.prefabs.find(prefab) {
        Some(template) => template.clone(),
        None => match PrefabTemplate::read_file(source, files, prefab) {
            Ok(template) => Rc::new(template),
            Err(_) => return,
        },
    };
    for part in &template.entities {
        let place = Place {
            root,
            template: template.clone(),
            local: part.uuid,
        };
        index.insert(template.instance_uuid(root, part.uuid), place);
    }
}

fn index_live_instances(source: &World, files: &dyn Files) -> InstanceIndex {
    let mut index = InstanceIndex::new();
    for (root, prefab) in source.query::<(EntityId, &Prefab)>() {
        index_instance(
            source,
            files,
            uuid_of(source, root),
            &prefab.path,
            &mut index,
        );
    }
    index
}

fn index_scene_instances(source: &World, files: &dyn Files, scene: &Json) -> InstanceIndex {
    let mut index = InstanceIndex::new();
    for entry in scene["entities"].elements() {
        let prefab = entry["components"].get("Prefab");
        if let (Some(prefab), Some(root)) = (prefab, uuid_of_entry(entry)) {
            index_instance(
                source,
                files,
                root,
                &PrefabPath::from_text(prefab.str_or("path", "")),
                &mut index,
            );
        }
    }
    index
}

/// A part put back under an instance after the prefab lost it is one of the instance's again.
fn index_parts_put_back(edits: &SceneEditSet, index: &mut InstanceIndex) {
    loop {
        let found = edits.iter().find_map(|(uuid, recorded)| {
            let local = recorded
                .prefab_local_uuid
                .filter(|_| !index.contains_key(&uuid))?;
            let place = Place {
                local,
                ..index
                    .get(&parent_of_entry(&recorded.spawned_entry)?)?
                    .clone()
            };
            (place.template.instance_uuid(place.root, local) == uuid).then_some((uuid, place))
        });
        let Some((uuid, place)) = found else { break };
        index.insert(uuid, place);
    }
}

/// Of the edits of an instance's root, what stays in the scene and what goes to the prefab.
fn split_root_edits(
    source: &World,
    place: &Place,
    recorded: &EntityEdits,
) -> (EntityEdits, EntityEdits) {
    let parts = &place.template.entities[1..];
    let members: BTreeSet<_> = parts
        .iter()
        .map(|part| {
            place
                .template
                .instance_uuid(place.root, part.uuid)
                .to_string()
        })
        .collect();
    let split = |components: &BTreeMap<String, Json>| {
        let (mut stay, mut to_prefab) = (Json::object(), Json::object());
        for (component, fields) in components {
            if is_instance_root_component(component) {
                stay.set(component, fields.clone());
                continue;
            }
            if fields.members().is_empty() {
                to_prefab.set(component, Json::object());
            }
            for (key, value) in fields.members() {
                let links_out = is_link_field(source, component, key)
                    && !value.as_str().is_some_and(|text| members.contains(text));
                let side = if links_out { &mut stay } else { &mut to_prefab };
                side.entry_object(component).set(key, value.clone());
            }
        }
        (stay, to_prefab)
    };
    let (removed_here, removed_in_prefab) = recorded
        .removed_components
        .iter()
        .cloned()
        .partition(|component| is_instance_root_component(component));
    let mut stay = EntityEdits {
        changed_fields: BTreeMap::new(),
        removed_components: removed_here,
        prefab_local_uuid: None,
        ..recorded.clone()
    };
    let changed = if recorded.is_spawned() {
        match recorded.spawned_entry.get("components") {
            Some(components) => {
                let (kept, to_prefab) = split(components.members());
                stay.spawned_entry.set("components", kept);
                to_prefab
            }
            None => Json::object(),
        }
    } else {
        let (kept, to_prefab) = split(&recorded.changed_fields);
        stay.changed_fields.clone_from(kept.members());
        to_prefab
    };
    let to_prefab = EntityEdits {
        changed_fields: changed.members().clone(),
        removed_components: removed_in_prefab,
        recorded_at: recorded.recorded_at.clone(),
        ..EntityEdits::default()
    };
    (stay, to_prefab)
}

/// The one place that decides which edits belong to a prefab file: these leave `edits`, the scene's own stay.
fn take_edits_of_prefabs(
    source: &World,
    instances: &InstanceIndex,
    edits: &mut SceneEditSet,
) -> SceneEditSet {
    let mut taken = SceneEditSet::default();
    let mut remaining = edits.clone();
    for (uuid, recorded) in edits.iter() {
        let Some(place) = instances.get(&uuid) else {
            continue;
        };
        if recorded.is_spawned() && !place.is_root() && recorded.prefab_local_uuid.is_none() {
            continue;
        }
        let (stay, to_prefab) = if place.is_root() {
            split_root_edits(source, place, recorded)
        } else {
            (EntityEdits::default(), recorded.clone())
        };
        if !to_prefab.is_empty() {
            taken.set(uuid, to_prefab);
            remaining.set(uuid, stay);
        }
    }
    *edits = remaining;
    taken
}

pub struct PrefabFileChange {
    pub prefab: PrefabPath,
    pub new_file: Json,
    pub instance_count: usize,
    /// Values that two instances set differently, of which the newer stays.
    pub overruled_count: usize,
}

#[derive(Default)]
struct PrefabFileEdits {
    edits: SceneEditSet,
    overruled_count: usize,
}

/// The prefab files with what the instances of the world change in them. The edits that went there leave `edits`; all
/// stay when one of the files cannot take them.
pub fn take_prefab_file_changes(
    source: &World,
    files: &dyn Files,
    edits: &mut SceneEditSet,
) -> Result<Vec<PrefabFileChange>> {
    let mut instances = index_live_instances(source, files);
    index_parts_put_back(edits, &mut instances);
    let mut instance_counts = BTreeMap::<&str, usize>::new();
    let mut to_local = BTreeMap::<Uuid, Renamed>::new();
    for (uuid, place) in &instances {
        *instance_counts
            .entry(place.template.path.as_str())
            .or_default() += usize::from(place.is_root());
        to_local
            .entry(place.root)
            .or_default()
            .insert(uuid.to_string(), place.local.to_string());
    }
    let mut remaining = edits.clone();
    let mut by_file = BTreeMap::<&str, PrefabFileEdits>::new();
    for (uuid, to_prefab) in take_edits_of_prefabs(source, &instances, &mut remaining).iter() {
        let place = &instances[&uuid];
        let mut local = to_prefab.clone();
        rename_strings(&mut local.spawned_entry, &to_local[&place.root]);
        local
            .changed_fields
            .values_mut()
            .for_each(|fields| rename_strings(fields, &to_local[&place.root]));
        let merged = by_file.entry(place.template.path.as_str()).or_default();
        if let Some(earlier) = merged.edits.find(place.local) {
            let mut both = earlier.clone();
            merged.overruled_count += both.merge_newer(&local);
            local = both;
        }
        merged.edits.set(place.local, local);
    }
    let patches = by_file
        .into_iter()
        .map(|(path, merged)| {
            let prefab = PrefabPath::from_text(path);
            let new_file = patch_prefab_file(source, files, &prefab, &merged.edits)?;
            let instance_count = instance_counts[path];
            Ok(PrefabFileChange {
                prefab,
                new_file,
                instance_count,
                overruled_count: merged.overruled_count,
            })
        })
        .collect::<Result<_>>()?;
    *edits = remaining;
    Ok(patches)
}

fn patch_prefab_file(
    source: &World,
    files: &dyn Files,
    prefab: &PrefabPath,
    edits: &SceneEditSet,
) -> Result<Json> {
    let path = prefab.as_str();
    let parsed = files
        .read_json(path)
        .context("prefab instance edits cannot be saved")?;
    if !parsed.is_object() {
        bail!("prefab instance edits cannot be saved: '{path}' is not a JSON object");
    }
    let mut whole = read_whole_prefab(source, files, prefab, &parsed).context(path)?;
    if let Some(missing) = edits.apply_to(&mut whole).first() {
        let message = format!(
            "prefab file '{path}' no longer has entity {missing}, which an instance in the scene changed; reload the \
             scene, then edit again"
        );
        return Err(Error::not_found(message));
    }
    let destroyed = edits
        .iter()
        .filter(|(_, recorded)| recorded.is_despawned())
        .map(|(uuid, _)| uuid);
    erase_entities(&mut whole, destroyed.collect());
    let file = make_prefab_file(source, files, prefab, whole).context(path)?;
    PrefabTemplate::read_json(source, files, prefab, &file)
        .and_then(|checked| source.check_instances_can_hold(prefab, &checked.root().components))
        .context(format!(
            "instance edits cannot be saved into prefab '{path}'"
        ))?;
    check_variants(source, files, prefab, &file).context(format!("prefab '{path}'"))?;
    Ok(file)
}

/// Takes out the edits that a scene cannot hold.
pub fn take_instance_edits(
    source: &World,
    files: &dyn Files,
    edits: &mut SceneEditSet,
) -> SceneEditSet {
    take_edits_of_prefabs(source, &index_live_instances(source, files), edits)
}

pub fn apply_instance_edits(target: &mut World, instance_edits: &SceneEditSet) -> Result<()> {
    for (uuid, edits) in instance_edits
        .iter()
        .filter(|(_, edits)| !edits.is_despawned())
    {
        let context = format!("instance entity {uuid}");
        let Some(entity) = target.entities().find_by_uuid(uuid) else {
            return Err(Error::not_found(format!("{context} is not in the scene")));
        };
        if let Some(name) = edits.new_name() {
            let name = name.to_owned();
            target.insert(entity, Name { name });
        }
        let components = Json::Object(edits.changed_fields.clone());
        target
            .patch_components_json(entity, &components, FieldFilter::Saved)
            .context(&context)?;
        let removed: Vec<_> = edits.removed_components.iter().cloned().collect();
        target
            .remove_components_by_name(entity, &removed)
            .context(context)?;
    }
    for (uuid, _) in instance_edits
        .iter()
        .filter(|(_, edits)| edits.is_despawned())
    {
        if let Some(entity) = target.entities().find_by_uuid(uuid) {
            target.despawn(entity);
        }
    }
    Ok(())
}

#[derive(Debug, Default)]
pub struct EditedScene {
    pub scene: Json,
    pub instance_edits: SceneEditSet,
    pub skipped: Vec<Uuid>,
}

pub fn put_edits_into_scene(
    source: &World,
    files: &dyn Files,
    mut scene: Json,
    mut edits: SceneEditSet,
) -> EditedScene {
    let instance_edits = if edits.is_empty() {
        // A game that changes its level: the prefabs of the next one are not read here only to find no edits.
        SceneEditSet::default()
    } else {
        // The edits themselves add instances and change prefab paths, so only the edited scene names every instance.
        let mut with_all_edits = scene.clone();
        edits.apply_to(&mut with_all_edits);
        let instances = index_scene_instances(source, files, &with_all_edits);
        take_edits_of_prefabs(source, &instances, &mut edits)
    };
    let skipped = edits.apply_to(&mut scene);
    EditedScene {
        scene,
        instance_edits,
        skipped,
    }
}
