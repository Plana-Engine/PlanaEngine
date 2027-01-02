//! Brings the content of a game from before a change of a file format to today's formats, when the engine opens it.
//!
//! A change that renames or removes what a content file holds adds its step to the end of `STEPS` in the same commit.
//! The test `tests/all/old_content.rs` fails for a component or tuning whose old name no step converts.

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};

use log::{info, warn};
use plana_core::asset_path::{PREFAB_SUFFIX, PrefabPath, SCENE_SUFFIX};
use plana_core::error::{Result, ResultContext as _};
use plana_core::files::Files as _;
use plana_core::json::Json;
use plana_core::scene_files::{ENTITY_SUFFIX, divide_old_scene};
use plana_core::{bail, json_object};
use plana_platform::disk::{path_text, read_json_file, write_file_atomic};
use plana_platform::file_system::{Access, FileSystem, FileSystemConfig};
use plana_platform::known_games::find_project_file;

const ROOT: &str = "content://";
/// In the `.plana` file: how many steps the content has passed.
pub const VERSION_KEY: &str = "content_version";

/// Leaves what is converted already as it is.
type Step = fn(&mut OldContent);

struct OldContent {
    project: Option<PathBuf>,
    files: FileSystem,
    /// The steps after the one that failed leave them alone.
    failed: BTreeSet<String>,
}

/// In the order of the changes. A step is never taken out or moved, as games remember how many they have passed.
const STEPS: &[Step] = &[
    list_mirrored_clips_once,
    leave_cycling_to_the_game,
    name_2d_axes,
    divide_scenes,
    drop_gi_volumes,
    make_terrains_meshes,
    simplify_mesh_colliders,
    drop_weather,
    keep_old_instance_placements,
];

pub const fn current_content_version() -> usize {
    STEPS.len()
}

/// A file that is wrong stays as it is, and the engine says why when it opens it. The steps go on from there the next time.
pub fn convert_old_game(game: &Path) -> Result<()> {
    let project_file = find_project_file(game)?;
    let mut project = read_json_file(&project_file)?;
    let passed = project[VERSION_KEY].as_usize().unwrap_or(0);
    if passed > current_content_version() {
        warn!(
            "{} was opened with a newer engine: this one may not read all its files",
            path_text(game)
        );
        return Ok(());
    }
    if passed == current_content_version() {
        return Ok(());
    }
    if run_steps(&game.join("content"), &STEPS[passed..], Some(game)) {
        project.set(VERSION_KEY, current_content_version());
        write_file_atomic(&project_file, project.to_canonical_text().as_bytes())?;
    }
    Ok(())
}

/// Of a folder outside Git in the engine's own content, which has no `.plana` file to remember the steps.
pub fn convert_local_content(content: &Path) {
    if content.is_dir() {
        run_steps(content, STEPS, None);
    }
}

/// Whether nothing went wrong.
fn run_steps(content: &Path, steps: &[Step], project: Option<&Path>) -> bool {
    let mut files = FileSystem::default();
    files.mount_folder("content", content, 0, Access::ReadWrite);
    let mut old = OldContent {
        project: project.map(Path::to_owned),
        files,
        failed: BTreeSet::new(),
    };
    steps.iter().for_each(|step| step(&mut old));
    old.failed.is_empty()
}

impl OldContent {
    fn list(&self, suffix: &str) -> Vec<String> {
        let mut paths = self.files.list(ROOT, suffix);
        paths.retain(|path| !path.starts_with("content://cooked/") && !self.failed.contains(path));
        paths
    }

    fn note_failure(&mut self, path: &str, result: Result<()>) {
        if let Err(error) = result {
            warn!("{path} was not converted: {}", error.message);
            self.failed.insert(path.to_owned());
        }
    }

    fn convert_files(
        &mut self,
        suffix: &str,
        mut convert: impl FnMut(&FileSystem, &mut Json) -> Result<()>,
    ) {
        let paths = self.list(suffix);
        for (path, bytes) in paths.iter().zip(self.files.read_all(&paths)) {
            let converted = convert_file(&self.files, path, bytes, &mut convert);
            self.note_failure(path, converted);
        }
    }

    fn convert_components(&mut self, convert: impl Fn(&FileSystem, &mut Json) -> Result<()>) {
        for suffix in [SCENE_SUFFIX, ENTITY_SUFFIX, PREFAB_SUFFIX] {
            self.convert_files(suffix, |files, file| {
                let Some(Json::Array(entities)) = file.get_mut("entities") else {
                    return Ok(());
                };
                let components = entities
                    .iter_mut()
                    .filter_map(|entity| entity.get_mut("components"));
                components
                    .filter(|it| it.is_object())
                    .try_for_each(|components| convert(files, components))
            });
        }
    }
}

fn convert_file(
    files: &FileSystem,
    path: &str,
    bytes: Result<Vec<u8>>,
    mut convert: impl FnMut(&FileSystem, &mut Json) -> Result<()>,
) -> Result<()> {
    let old = Json::parse(&bytes?)?;
    let mut json = old.clone();
    convert(files, &mut json)?;
    if json != old {
        files.write(path, &json.to_canonical_text())?;
        info!("{path} has today's format now");
    }
    Ok(())
}

fn rename_key(object: &mut Json, old: &str, new: &str) {
    if let Some(value) = object.get(old).cloned() {
        object.remove(old);
        object.set(new, value);
    }
}

fn rename_value(object: &mut Json, key: &str, old: &[&str], new: &str) {
    if object
        .get(key)
        .and_then(Json::as_str)
        .is_some_and(|value| old.contains(&value))
    {
        object.set(key, new);
    }
}

/// #1412: a clip of motion matching brings its mirror along.
fn list_mirrored_clips_once(old: &mut OldContent) {
    old.convert_files(".animgraph.json", |_, graph| {
        let matching = graph.get_mut("motion_matching");
        let Some(Json::Object(clips)) = matching.and_then(|matching| matching.get_mut("clips"))
        else {
            return Ok(());
        };
        let mirror_of = |path: &str| format!("{path}Mirror");
        // Beside its own mirror no clip is listed any more.
        if !clips
            .keys()
            .any(|path| clips.contains_key(&mirror_of(path)))
        {
            return Ok(());
        }
        let is_mirror = |path: &String| path.ends_with("Mirror");
        let originals: Vec<_> = clips
            .keys()
            .filter(|path| !is_mirror(path))
            .cloned()
            .collect();
        for path in originals {
            match clips.remove(&mirror_of(&path)) {
                None => clips
                    .get_mut(&path)
                    .into_iter()
                    .for_each(|clip| clip.set("mirrored", false)),
                Some(mirror) if mirror == clips[&path] => {}
                Some(_) => bail!("{path} and its mirror differ: make them alike in the file first"),
            }
        }
        Ok(())
    });
}

/// #1418: which key goes on to the next thing to interact with is up to the game's code.
fn leave_cycling_to_the_game(old: &mut OldContent) {
    old.convert_components(|_, components| {
        if let Some(interactor) = components.get_mut("Interactor") {
            interactor.remove("cycle_input_action");
        }
        Ok(())
    });
}

/// #1422: walking and looking around are named 2D axes.
fn name_2d_axes(old: &mut OldContent) {
    old.convert_files("tuning/input_bindings.json", |_, file| {
        let contexts = file
            .get_mut("values")
            .and_then(|values| values.get_mut("contexts"));
        let Some(Json::Object(contexts)) = contexts else {
            return Ok(());
        };
        let reads_move = |axis: &Json| {
            let mut sources = axis["sources"].texts();
            sources.any(|source| source.starts_with("MoveAxis"))
        };
        let is_old = |context: &Json| {
            let has_key = |key| context.contains(key);
            ["move", "camera_look"].into_iter().any(has_key)
                || context["axes"].members().values().any(reads_move)
        };
        if contexts.values().any(is_old) {
            contexts
                .values_mut()
                .filter(|it| it.is_object())
                .for_each(name_axes_of_context);
        }
        Ok(())
    });
}

fn name_axes_of_context(context: &mut Json) {
    let walk = context.get("move").filter(|keys| keys.is_object()).cloned();
    if let Some(Json::Object(axes)) = context.get_mut("axes") {
        axes.values_mut()
            .for_each(|axis| read_stick_of_move(axis, walk.as_ref()));
    }
    // Without the key a context turned the camera.
    let looks = context.get("camera_look").and_then(Json::as_bool) != Some(false);
    context.remove("move");
    context.remove("camera_look");
    if looks {
        let look = json_object! { "sources": vec!["MouseMove", "RightStick"] };
        context.entry_object("axes_2d").set("look", look);
    }
    if let Some(mut walk) = walk {
        rename_key(&mut walk, "forward", "up");
        rename_key(&mut walk, "backward", "down");
        walk.set("sources", vec!["LeftStick"]);
        context.entry_object("axes_2d").set("move", walk);
    }
}

/// An axis could read the whole move vector: its keys and the left stick.
fn read_stick_of_move(axis: &mut Json, walk: Option<&Json>) {
    for (old, new, positive, negative) in [
        ("MoveAxisX", "LeftStickX", "right", "left"),
        ("MoveAxisY", "LeftStickY", "forward", "backward"),
    ] {
        let sources: Vec<Json> = axis["sources"].elements().to_vec();
        if !sources.iter().any(|source| source.as_str() == Some(old)) {
            continue;
        }
        let mut read: Vec<Json> = Vec::new();
        for source in sources {
            let source = if source.as_str() == Some(old) {
                new.into()
            } else {
                source
            };
            if !read.contains(&source) {
                read.push(source);
            }
        }
        axis.set("sources", Json::Array(read));
        for (keys, direction) in [("positive_keys", positive), ("negative_keys", negative)] {
            let mut all = axis[keys].elements().to_vec();
            let added = walk.map_or(&[][..], |walk| walk[direction].elements());
            all.extend(
                added
                    .iter()
                    .filter(|key| !axis[keys].elements().contains(key))
                    .cloned(),
            );
            if !all.is_empty() {
                axis.set(keys, Json::Array(all));
            }
        }
    }
}

/// #1444: each entity of a scene has a file of its own.
fn divide_scenes(old: &mut OldContent) {
    for scene in old.list(SCENE_SUFFIX) {
        let divided = divide_old_scene(&old.files, &scene);
        if matches!(divided, Ok(true)) {
            info!("{scene}: each entity has a file of its own now, in the folder beside it");
        }
        old.note_failure(&scene, divided.map(|_| ()));
    }
}

/// #1466: the light probes follow the camera.
fn drop_gi_volumes(old: &mut OldContent) {
    old.convert_components(|_, components| {
        components.remove("GiVolume");
        Ok(())
    });
}

/// #1469: a terrain is a mesh like any other, and its file names its materials.
fn make_terrains_meshes(old: &mut OldContent) {
    old.convert_components(|files, components| {
        let collider = &components["Collider"];
        let is_terrain =
            collider.str_or("shape", "") == "Terrain" || collider.contains("terrain_asset_path");
        let terrain = components.get("Terrain").cloned();
        if !is_terrain && terrain.is_none() {
            return Ok(());
        }
        let path = components["Collider"]
            .str_or("terrain_asset_path", "")
            .to_owned();
        if let Some(terrain) = terrain {
            if let Some(file) = path.strip_prefix("game://") {
                name_layers(files, &format!("{ROOT}{file}"), &terrain["layers"])?;
            }
            let mut mesh = json_object! { "mesh_asset_path": &*path };
            if let Some(casts) = terrain.get("cast_shadows") {
                mesh.set("cast_shadows", casts.clone());
            }
            components.remove("Terrain");
            components.set("Mesh", mesh);
        }
        if is_terrain {
            let collider = components.entry_object("Collider");
            rename_value(collider, "shape", &["Terrain"], "Mesh");
            rename_key(collider, "terrain_asset_path", "mesh_asset_path");
        }
        Ok(())
    });
}

fn name_layers(files: &FileSystem, terrain: &str, layers: &Json) -> Result<()> {
    let mut file = files.read_json(terrain).context(terrain)?;
    if layers.elements().is_empty() || file.contains("layers") {
        return Ok(());
    }
    file.set("layers", layers.clone());
    files.write(terrain, &file.to_canonical_text())
}

/// #1476: the cooker makes the collision of every model.
fn simplify_mesh_colliders(old: &mut OldContent) {
    old.convert_components(|_, components| {
        if let Some(collider) = components.get_mut("Collider") {
            rename_value(
                collider,
                "shape",
                &["ConvexHull", "StaticTriangleMesh"],
                "Mesh",
            );
        }
        Ok(())
    });
}

/// #1501: the engine has no weather any more.
fn drop_weather(old: &mut OldContent) {
    let is_weather = |path: &str| path.starts_with("engine://prefabs/weather/");
    old.convert_components(|_, components| {
        components.remove("Weather");
        if is_weather(components["Prefab"].str_or("path", "")) {
            components.remove("Prefab");
        }
        Ok(())
    });
    old.convert_files(PREFAB_SUFFIX, |_, prefab| {
        if is_weather(prefab.str_or("base_prefab", "")) {
            prefab.remove("base_prefab");
        }
        Ok(())
    });
    for path in old.list("tuning/weather.json") {
        let removed = old.files.remove_file(&path);
        old.note_failure(&path, removed);
    }
}

/// Only versioned games can distinguish an old omission from a new request to inherit.
fn keep_old_instance_placements(old: &mut OldContent) {
    let Some(project) = &old.project else {
        return;
    };
    let files = FileSystem::open(&FileSystemConfig {
        game_folder: Some(project.clone()),
        allows_disk_paths: false,
        ..Default::default()
    });
    let world = plana_world::world::World::new(1);
    let mut roots = BTreeMap::new();
    let read_root = |path: &str| -> Option<Json> {
        let file = files.read_json(path).ok()?;
        let document = plana_world::prefab::variant::read_whole_prefab(
            &world,
            &files,
            &PrefabPath::from_text(path),
            &file,
        )
        .ok()?;
        let root = document["entities"]
            .elements()
            .iter()
            .find(|entry| !entry["components"]["ChildOf"].contains("parent"))?;
        Some(root["components"]["Transform"].clone())
    };
    old.convert_files(ENTITY_SUFFIX, |_, file| {
        let Some(Json::Array(entries)) = file.get_mut("entities") else {
            return Ok(());
        };
        for entry in entries {
            let Some(components) = entry.get_mut("components") else {
                continue;
            };
            let Some(path) = components["Prefab"]["path"].as_str() else {
                continue;
            };
            let root = roots
                .entry(path.to_owned())
                .or_insert_with(|| read_root(path));
            // Some variants need the game's component types, which aren't loaded during conversion.
            // If the prefab is unavailable, keep the old scene's effective values.
            for (key, identity) in [("rotation", 0.0), ("scale", 1.0)] {
                if components["Transform"].contains(key)
                    || root.as_ref().is_some_and(|t| {
                        t[key]
                            .elements()
                            .iter()
                            .all(|v| v.as_f64() == Some(identity))
                    })
                {
                    continue;
                }
                if components.contains("Transform") && !components["Transform"].is_object() {
                    bail!("expected Transform to be an object");
                }
                components
                    .entry_object("Transform")
                    .set(key, vec![identity; 3]);
            }
        }
        Ok(())
    });
}
