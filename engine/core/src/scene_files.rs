//! The files of a scene. `yard.scene.json` holds what is of the whole scene, and the folder `yard.scene/` beside it one
//! file for each entity that has no parent in the scene, with everything below that entity: `yard.scene/Crate.entity.json`.
//! So several people and agents change one scene without touching the same file.
//!
//! In memory a scene is one document with all its `entities`, as a prefab is in its file.

use std::collections::{BTreeMap, BTreeSet};

use rayon::prelude::*;

use crate::asset_path::SCENE_SUFFIX;
use crate::bail;
use crate::error::{Error, Result, ResultContext as _};
use crate::files::{Files, parse_json};
use crate::json::Json;
use crate::json_object;
use crate::names::file_name;
use crate::uuid::Uuid;

pub const ENTITY_SUFFIX: &str = ".entity.json";
/// Of the letters of a name; the folder and the end of the file name need room too.
const LONGEST_FILE_NAME: usize = 60;

/// `yard.scene/` of `yard.scene.json`.
pub fn entity_folder_of(scene: &str) -> Option<String> {
    let name = scene.strip_suffix(SCENE_SUFFIX)?;
    Some(format!("{name}.scene/"))
}

/// The scene of an entity file.
pub fn scene_of_entity_file(path: &str) -> Option<String> {
    let (folder, file) = path.rsplit_once('/')?;
    let scene = folder.strip_suffix(".scene")?;
    file.ends_with(ENTITY_SUFFIX)
        .then(|| format!("{scene}{SCENE_SUFFIX}"))
}

/// The file itself and, of a scene, its entity files.
pub fn list_files_of(files: &dyn Files, path: &str) -> Vec<String> {
    let entities = entity_folder_of(path).map(|folder| files.list(&folder, ENTITY_SUFFIX));
    let header = [path.to_owned()].into_iter();
    header.chain(entities.unwrap_or_default()).collect()
}

/// Whether the entities stand in the scene file itself, as they did before each had a file.
fn is_undivided(header: &Json) -> bool {
    header.contains("entities")
}

fn name_of(entry: &Json) -> &str {
    entry.str_or("name", "")
}

/// Without a UUID in its file an entity has the one that its name gives.
fn uuid_of(entry: &Json) -> Option<Uuid> {
    match entry.get("uuid") {
        Some(uuid) => Uuid::parse(uuid.as_str()?),
        None => Some(name_of(entry))
            .filter(|name| !name.is_empty())
            .map(Uuid::from_name),
    }
}

/// Windows refuses some letters and keeps some names for devices.
fn file_name_from(name: &str) -> String {
    const DEVICES: [&str; 4] = ["CON", "PRN", "AUX", "NUL"];
    let allowed = |letter: char| {
        if letter.is_control() || r#"<>:"/\|?*"#.contains(letter) {
            '_'
        } else {
            letter
        }
    };
    let name: String = name.chars().take(LONGEST_FILE_NAME).map(allowed).collect();
    let device = name.split('.').next().unwrap_or_default().trim_end();
    let device = device.to_ascii_uppercase();
    let is_port = ["COM", "LPT"].iter().any(|port| {
        let number = device.strip_prefix(port);
        number.is_some_and(|number| number.len() == 1)
    });
    if is_port || DEVICES.contains(&device.as_str()) {
        format!("_{name}")
    } else {
        name
    }
}

/// For each entry the place of the one above it that has no parent in the scene, or its own.
fn find_tops(entries: &[Json]) -> Vec<usize> {
    let mut by_uuid = BTreeMap::new();
    let mut by_name = BTreeMap::new();
    for (index, entry) in entries.iter().enumerate() {
        if let Some(uuid) = uuid_of(entry) {
            by_uuid.insert(uuid, index);
        }
        by_name.insert(name_of(entry), index);
    }
    let parents: Vec<_> = entries
        .iter()
        .map(|entry| {
            let parent = entry["components"]["ChildOf"].str_or("parent", "");
            match Uuid::parse(parent) {
                Some(uuid) => by_uuid.get(&uuid).copied(),
                None if parent.is_empty() => None,
                None => by_name.get(parent).copied(),
            }
        })
        .collect();
    let find_top = |index: usize| {
        let mut top = index;
        for _ in 0..entries.len() {
            match parents[top] {
                Some(parent) => top = parent,
                None => return top,
            }
        }
        // They are below each other, which loading the scene refuses.
        index
    };
    (0..entries.len()).map(find_top).collect()
}

/// For each entry the name of its file. It follows from the name of the entity, so two that are made with one name at the
/// same time meet as a conflict in Git. Entities that share a name, also but for upper and lower case, which is one file
/// on Windows, have the end of their UUID in it, as the start of some is a time.
fn name_files(entries: &[Json]) -> Vec<String> {
    let tops = find_tops(entries);
    let is_top = |index: &usize| tops[*index] == *index;
    let mut counts = BTreeMap::new();
    for index in (0..entries.len()).filter(is_top) {
        let name = file_name_from(name_of(&entries[index]));
        *counts.entry(name.to_lowercase()).or_insert(0) += 1;
    }
    let name_file = |&top: &usize| {
        let entity = name_of(&entries[top]);
        let name = file_name_from(entity);
        let is_whole = entity.chars().count() <= LONGEST_FILE_NAME;
        if is_whole && !name.is_empty() && counts.get(&name.to_lowercase()) == Some(&1) {
            return format!("{name}{ENTITY_SUFFIX}");
        }
        let uuid = uuid_of(&entries[top]).unwrap_or(Uuid::NIL).to_string();
        format!("{name}~{}{ENTITY_SUFFIX}", &uuid[uuid.len() - 8..])
    };
    tops.iter().map(name_file).collect()
}

fn parse_entity_file(path: &str, bytes: Result<Vec<u8>>) -> Result<Vec<Json>> {
    let mut file = parse_json(path, &bytes?)?;
    let is_known = file.members().keys().eq(["entities"]);
    match file.get_mut("entities") {
        Some(Json::Array(entries)) if is_known => Ok(std::mem::take(entries)),
        _ => bail!("'{path}' must hold the array 'entities' and nothing else"),
    }
}

/// Each entity is in the file that `name_files` says, so that nobody makes a second one with its name unseen.
fn check_places(folder: &str, entries: &[Json], paths: &[&str]) -> Result<()> {
    let mut seen = BTreeMap::new();
    for (entry, path) in entries.iter().zip(paths) {
        let Some(uuid) = uuid_of(entry) else {
            continue;
        };
        if let Some(other) = seen.insert(uuid, path) {
            let name = name_of(entry);
            bail!(
                "'{path}' and '{other}' both hold an entity '{name}' with the uuid {uuid}, which is also what an entity \
                 without one gets from its name: give one of them another name"
            );
        }
    }
    let mut problems = BTreeSet::new();
    for ((entry, path), file) in entries.iter().zip(paths).zip(name_files(entries)) {
        if file_name(path) != file {
            let name = name_of(entry);
            problems.insert(format!(
                "entity '{name}' is in '{path}' and belongs in '{folder}{file}': a file has the name of the entity \
                 without a parent and holds what is below it"
            ));
        }
    }
    if problems.is_empty() {
        return Ok(());
    }
    let problems: Vec<_> = problems.into_iter().collect();
    Err(Error::invalid(problems.join("\n")))
}

fn folder_of(scene: &str) -> Result<String> {
    entity_folder_of(scene).ok_or_else(|| {
        let message = format!("'{scene}' is no scene: its name must end in {SCENE_SUFFIX}");
        Error::invalid(message)
    })
}

/// The whole scene as one document.
pub fn read_scene(files: &dyn Files, path: &str) -> Result<Json> {
    let folder = folder_of(path)?;
    let mut scene = files.read_json(path)?;
    if !scene.is_object() {
        bail!("'{path}' must hold a JSON object");
    }
    if is_undivided(&scene) {
        bail!(
            "'{path}' holds its entities itself, but each one without a parent has a file of its own in '{folder}' now; \
             plana divides those of an old game when it opens it: remove 'content_version' from its .plana file for one \
             that was added later"
        );
    }
    let entity_files = files.list(&folder, ENTITY_SUFFIX);
    let mut entries = Vec::new();
    let mut paths = Vec::new();
    let read = files.read_all(&entity_files).into_par_iter();
    let parsed: Vec<_> = read
        .zip(&entity_files)
        .map(|(bytes, file)| parse_entity_file(file, bytes))
        .collect();
    for (file, in_file) in entity_files.iter().zip(parsed) {
        entries.append(&mut in_file?);
        paths.resize(entries.len(), file.as_str());
    }
    check_places(&folder, &entries, &paths)?;
    scene.set("entities", Json::Array(entries));
    Ok(scene)
}

/// The entities of each file, by the name of the file.
fn divide(scene: &Json) -> Result<BTreeMap<String, Vec<Json>>> {
    let entries = scene["entities"].elements();
    let tops = find_tops(entries);
    let mut entries_of = BTreeMap::<String, Vec<Json>>::new();
    let mut top_of = BTreeMap::new();
    for (index, file) in name_files(entries).into_iter().enumerate() {
        if *top_of.entry(file.clone()).or_insert(tops[index]) != tops[index] {
            bail!("two entities would both be written to '{file}'; give one another name");
        }
        let in_file = entries_of.entry(file).or_default();
        let place = if tops[index] == index {
            0
        } else {
            in_file.len()
        };
        in_file.insert(place, entries[index].clone());
    }
    Ok(entries_of)
}

pub fn write_scene(files: &dyn Files, path: &str, scene: &Json) -> Result<()> {
    write_scene_changes(files, path, None, scene)
}

/// Writes only the files of entities that differ from those `in_files`, which the scene was read as, and deletes those of
/// entities that are gone. So a file that someone else wrote in other words stays as it is.
pub fn write_scene_changes(
    files: &dyn Files,
    path: &str,
    in_files: Option<&Json>,
    scene: &Json,
) -> Result<()> {
    let folder = folder_of(path)?;
    let entries_of: BTreeMap<_, _> = divide(scene)?
        .into_iter()
        .map(|(file, entries)| (format!("{folder}{file}"), entries))
        .collect();
    let before = in_files.map(divide).transpose()?.unwrap_or_default();
    let mut gone = files.list(&folder, ENTITY_SUFFIX);
    gone.retain(|file| !entries_of.contains_key(file));

    // Where the case of letters does not count, a file must go before the one that takes its place.
    let new: BTreeSet<_> = entries_of.keys().map(|file| file.to_lowercase()).collect();
    let (replaced, gone): (Vec<_>, Vec<_>) = gone
        .into_iter()
        .partition(|file| new.contains(&file.to_lowercase()));
    replaced.iter().try_for_each(|file| files.remove(file))?;
    for (file, entries) in entries_of {
        if before.get(file_name(&file)) == Some(&entries) {
            continue;
        }
        let entity_file = json_object! { "entities": Json::Array(entries) };
        write_if_changed(files, &file, &entity_file)?;
    }
    let header = header_of(scene);
    if in_files.map(header_of).as_ref() != Some(&header) {
        write_if_changed(files, path, &header)?;
    }
    gone.iter().try_for_each(|file| files.remove(file))
}

fn header_of(scene: &Json) -> Json {
    let mut header = scene.clone();
    header.remove("entities");
    header
}

fn write_if_changed(files: &dyn Files, path: &str, json: &Json) -> Result<()> {
    let text = json.to_canonical_text();
    let is_same =
        files.exists(path) && files.read(path).is_ok_and(|bytes| bytes == text.as_bytes());
    if is_same {
        return Ok(());
    }
    files.write(path, &text)
}

/// Gives the entities of a scene from before `yard.scene/` their files. Returns whether it was one.
pub fn divide_old_scene(files: &dyn Files, path: &str) -> Result<bool> {
    let scene = files.read_json(path)?;
    if !is_undivided(&scene) {
        return Ok(false);
    }
    write_scene(files, path, &scene).context(path)?;
    Ok(true)
}
