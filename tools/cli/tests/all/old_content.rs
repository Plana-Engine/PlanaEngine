//! Games from before a change of a file format open in today's engine.

use std::collections::BTreeSet;
use std::fs;
use std::path::Path;

use plana_cli::game::find_game;
use plana_cli::old_content::{convert_local_content, current_content_version};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::logging::capture;
use plana_core::reflect::{FieldFilter, TypeInfo};
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::Runtime;
use tempfile::TempDir;

use crate::new_game::make;

fn write(folder: &Path, path: &str, text: &str) {
    let path = folder.join(path);
    fs::create_dir_all(path.parent().unwrap()).unwrap();
    fs::write(path, text).unwrap();
}

fn read(folder: &Path, path: &str) -> Json {
    Json::parse(&fs::read(folder.join(path)).unwrap()).unwrap()
}

fn json(text: &str) -> Json {
    Json::parse(text.as_bytes()).unwrap()
}

fn converted(path: &str, text: &str) -> Json {
    let folder = TempDir::new().unwrap();
    write(folder.path(), path, text);
    convert_local_content(folder.path());
    // A step can take a whole file away.
    let left = || {
        let is_there = folder.path().join(path).exists();
        is_there.then(|| read(folder.path(), path))
    };
    let once = left();
    convert_local_content(folder.path());
    assert_eq!(left(), once, "converted again");
    once.unwrap_or_default()
}

#[test]
fn a_game_is_converted_once() {
    let folder = TempDir::new().unwrap();
    let game = folder.path().join("space_race");
    make(&game, None).unwrap();
    let project = "space_race.plana";
    let version = current_content_version() as u64;
    assert_eq!(
        read(&game, project)["content_version"].as_u64(),
        Some(version)
    );

    const HULL: &str = r#"{"schema_version": 5, "entities": [{"components": {"Collider": {"shape": "ConvexHull"}}}]}"#;
    let prefab = "content/prefabs/rock.prefab.json";
    let shape = || {
        let file = read(&game, prefab);
        file["entities"].elements()[0]["components"]["Collider"]
            .str_or("shape", "")
            .to_owned()
    };
    let open = || find_game(game.to_str().unwrap()).unwrap();
    write(&game, prefab, HULL);
    open();
    assert_eq!(shape(), "ConvexHull", "a game of today is not searched");

    let mut old = read(&game, project);
    old.remove("content_version");
    write(&game, project, &old.to_canonical_text());
    write(&game, "content/prefabs/broken.prefab.json", "{");
    open();
    assert_eq!(shape(), "Mesh");
    assert!(
        !read(&game, project).contains("content_version"),
        "one file is left"
    );

    fs::remove_file(game.join("content/prefabs/broken.prefab.json")).unwrap();
    open();
    assert_eq!(
        read(&game, project)["content_version"].as_u64(),
        Some(version)
    );
}

#[test]
fn a_mirrored_clip_is_listed_once() {
    let clips = |clips: &str| {
        let graph = format!(r#"{{"motion_matching": {{"clips": {clips}}}}}"#);
        converted("a.animgraph.json", &graph)["motion_matching"]["clips"].clone()
    };
    assert_eq!(
        clips(r#"{"turn": {"cost": 2}, "turnMirror": {"cost": 2}, "idle": {}}"#),
        json(r#"{"turn": {"cost": 2}, "idle": {"mirrored": false}}"#)
    );
    for kept in [
        r#"{"turn": {}, "leapMirror": {}}"#,
        r#"{"turn": {"cost": 2}, "turnMirror": {}}"#,
    ] {
        assert_eq!(clips(kept), json(kept));
    }
}

#[test]
fn walking_and_looking_become_2d_axes() {
    let old = r#"{"schema_version": 1, "values": {"contexts": {
        "Walk": {
            "move": {"forward": ["KeyW"], "backward": ["KeyS"], "left": ["KeyA"], "right": ["KeyD"]},
            "axes": {"turn": {"positive_keys": ["KeyD", "KeyE"], "sources": ["MoveAxisX"]}}
        },
        "Menu": {"camera_look": false, "actions": {"back": ["Escape"]}}
    }}}"#;
    let contexts = converted("tuning/input_bindings.json", old)["values"]["contexts"].clone();
    let new = r#"{
        "Walk": {
            "axes": {"turn": {
                "positive_keys": ["KeyD", "KeyE"], "negative_keys": ["KeyA"], "sources": ["LeftStickX"]
            }},
            "axes_2d": {
                "look": {"sources": ["MouseMove", "RightStick"]},
                "move": {"up": ["KeyW"], "down": ["KeyS"], "left": ["KeyA"], "right": ["KeyD"], "sources": ["LeftStick"]}
            }
        },
        "Menu": {"actions": {"back": ["Escape"]}}
    }"#;
    assert_eq!(contexts, json(new));
}

#[test]
fn a_terrain_becomes_a_mesh_and_its_file_names_the_layers() {
    let folder = TempDir::new().unwrap();
    let ground = r#"{"schema_version": 5, "entities": [{"components": {
        "Collider": {"shape": "Terrain", "surface": "Dirt", "terrain_asset_path": "game://hills.terrain.json"},
        "Terrain": {"cast_shadows": false, "layers": [{"material_asset_path": "game://grass"}]}
    }}]}"#;
    write(folder.path(), "ground.prefab.json", ground);
    write(
        folder.path(),
        "hills.terrain.json",
        r#"{"cell_size_m": 1.0}"#,
    );
    convert_local_content(folder.path());
    let new = r#"{
        "Collider": {"shape": "Mesh", "surface": "Dirt", "mesh_asset_path": "game://hills.terrain.json"},
        "Mesh": {"cast_shadows": false, "mesh_asset_path": "game://hills.terrain.json"}
    }"#;
    let prefab = read(folder.path(), "ground.prefab.json");
    assert_eq!(prefab["entities"].elements()[0]["components"], json(new));
    assert_eq!(
        read(folder.path(), "hills.terrain.json"),
        json(r#"{"cell_size_m": 1.0, "layers": [{"material_asset_path": "game://grass"}]}"#)
    );
}

#[test]
fn weather_is_taken_out_of_scenes_and_prefabs() {
    let components = |path: &str, text: &str| {
        let file = converted(path, text);
        assert!(!file.contains("base_prefab"));
        file["entities"].elements()[0]["components"].clone()
    };
    let placed = r#"{"entities": [{"components": {
        "Prefab": {"path": "engine://prefabs/weather/rain.prefab.json"}, "Transform": {}
    }}]}"#;
    let left = components("a.scene/Weather.entity.json", placed);
    assert_eq!(left, json(r#"{"Transform": {}}"#));
    let variant = r#"{"schema_version": 5, "base_prefab": "engine://prefabs/weather/snow.prefab.json",
        "entities": [{"name": "Snow", "components": {"Environment": {}, "Weather": {"snow_depth_m": 0.1}}}]}"#;
    let left = components("snow.prefab.json", variant);
    assert_eq!(left, json(r#"{"Environment": {}}"#));
}

#[test]
fn a_file_that_cannot_be_converted_stays_and_is_named() {
    let folder = TempDir::new().unwrap();
    write(folder.path(), "a.prefab.json", "{");
    write(
        folder.path(),
        "b.prefab.json",
        r#"{"entities": [3, {"components": 3}, {"components": {"Collider": 3}}]}"#,
    );
    let ((), lines) = capture(|| convert_local_content(folder.path()));
    let lines: Vec<_> = lines.into_iter().map(|(_, line)| line).collect();
    assert_eq!(lines.len(), 1, "{lines:?}");
    assert!(lines[0].contains("a.prefab.json was not converted"));
    assert_eq!(fs::read(folder.path().join("a.prefab.json")).unwrap(), b"{");
}

/// What a scene, a prefab or a tuning file could hold since the first release of the Rust engine (0.1.80), one a line:
/// `Collider`, its field `Collider/shape` and the value `Collider/shape=Mesh`; `[]` stands for each element of a list
/// and `{}` for each entry of a map.
const KNOWN_NAMES: &str = include_str!("content_names.txt");
const TUNING: &str = "tuning:";

fn add_names(schema: &Json, place: &str, names: &mut BTreeSet<String>) {
    for choices in ["anyOf", "oneOf"] {
        let choices = schema[choices].elements().iter();
        choices.for_each(|schema| add_names(schema, place, names));
    }
    names.extend(
        schema["enum"]
            .texts()
            .map(|value| format!("{place}={value}")),
    );
    for (key, field) in schema["properties"].members() {
        let place = format!("{place}/{key}");
        add_names(field, &place, names);
        names.insert(place);
    }
    add_names_inside(&schema["items"], &format!("{place}/[]"), names);
    add_names_inside(
        &schema["additionalProperties"],
        &format!("{place}/{{}}"),
        names,
    );
}

fn add_names_inside(schema: &Json, place: &str, names: &mut BTreeSet<String>) {
    if schema.is_object() {
        add_names(schema, place, names);
    }
}

fn add_saved_names(info: &TypeInfo, place: &str, names: &mut BTreeSet<String>) {
    let mut schema = info.json_schema();
    let left_out = info
        .fields
        .iter()
        .filter(|field| !field.passes(FieldFilter::Saved));
    left_out.for_each(|field| schema["properties"].remove(field.key));
    add_names(&schema, place, names);
}

fn names_of_today() -> BTreeSet<String> {
    let config = RuntimeConfig {
        platform: PlatformConfig {
            mode: PlatformMode::Headless,
            ..PlatformConfig::default()
        },
        ..RuntimeConfig::default()
    };
    let runtime = Runtime::new(config, None).unwrap();
    let mut names = BTreeSet::new();
    let components = runtime.world.component_types().into_iter();
    for info in components.filter(|info| !info.runtime_only) {
        names.insert(info.name.to_owned());
        add_saved_names(info, info.name, &mut names);
    }
    for tuning in runtime.world.tunings() {
        add_saved_names(tuning.info, &format!("{TUNING}{}", tuning.name), &mut names);
    }
    names
}

fn object(key: &str, value: Json) -> Json {
    let mut object = Json::object();
    object.set(key, value);
    object
}

/// The smallest file that holds the name, and its place in a game.
fn file_with(name: &str) -> (String, Json) {
    let (place, value) = name.split_once('=').unwrap_or((name, ""));
    let mut parts = place.split('/');
    let owner = parts.next().unwrap();
    let inside = parts
        .rev()
        .fold(Json::from(value), |inside, part| match part {
            "[]" => Json::Array(vec![inside]),
            "{}" => object("any", inside),
            key => object(key, inside),
        });
    let inside = if inside.is_object() {
        inside
    } else {
        Json::object()
    };
    if let Some(tuning) = owner.strip_prefix(TUNING) {
        let file = json_object! { "schema_version": 1, "values": inside };
        return (format!("tuning/{tuning}.json"), file);
    }
    let entity = json_object! { "components": object(owner, inside) };
    let file = json_object! { "schema_version": 5, "entities": vec![entity] };
    ("a.prefab.json".to_owned(), file)
}

#[test]
fn every_name_that_content_could_hold_is_there_or_converted() {
    let known: BTreeSet<_> = KNOWN_NAMES.lines().map(str::to_owned).collect();
    let today = names_of_today();
    let is_kept = |name: &&String| {
        let (path, file) = file_with(name);
        converted(&path, &file.to_canonical_text()) == file
    };
    let lost: Vec<_> = known.difference(&today).filter(is_kept).collect();
    assert!(
        lost.is_empty(),
        "games may hold these names, which the engine does not know any more: add a step to \
         tools/cli/src/old_content.rs that converts them\n{lost:#?}"
    );
    let new: Vec<_> = today.difference(&known).cloned().collect();
    if new.is_empty() {
        return;
    }
    let file = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/all/content_names.txt");
    let all: Vec<_> = known.union(&today).cloned().collect();
    fs::write(&file, all.join("\n") + "\n").unwrap();
    panic!(
        "{} has {} new names now: commit it",
        file.display(),
        new.len()
    );
}

#[test]
fn old_prefab_placement_preserves_the_pose_without_pinning_unaffected_fields() {
    let folder = TempDir::new().unwrap();
    let game = folder.path().join("court");
    make(&game, None).unwrap();
    let mut project = read(&game, "court.plana");
    project.set("content_version", 8);
    write(&game, "court.plana", &project.to_canonical_text());
    let lens = "content/prefabs/lens.prefab.json";
    write(
        &game,
        lens,
        r#"{"schema_version":5,"entities":[{"name":"Lens","components":{"Transform":{"rotation":[-64,0,0]}}}]}"#,
    );
    let path = "content/scenes/main.scene/Lens.entity.json";
    write(
        &game,
        path,
        r#"{"entities":[{"name":"Lens","components":{"Prefab":{"path":"game://prefabs/lens.prefab.json"},"Transform":{"position":[0,16,8]}}}]}"#,
    );
    let open = || find_game(game.to_str().unwrap()).unwrap();
    open();
    let mut file = read(&game, path);
    assert_eq!(
        file["entities"][0]["components"]["Transform"],
        json(r#"{"position":[0,16,8],"rotation":[0,0,0]}"#)
    );
    file["entities"][0]["components"]["Transform"].remove("rotation");
    write(&game, path, &file.to_canonical_text());
    open();
    assert_eq!(read(&game, path), file);
}
