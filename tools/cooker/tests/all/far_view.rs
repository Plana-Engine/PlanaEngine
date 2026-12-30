//! A large level seen from afar: what is parked is still in the picture, as meshes that the running engine had cooked.

use std::collections::HashSet;
use std::path::Path;
use std::time::{Duration, Instant};

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_core::scene_files::write_scene;
use plana_core::uuid::Uuid;
use plana_platform::file_system::{Access, FileSystem};
use plana_render::Picture;
use plana_render::scene::ObjectShape;
use plana_rhi::can_tests_draw;
use plana_runtime::config::{GraphicsMode, RuntimeConfig};
use plana_runtime::runtime::Runtime;
use plana_world::components::{Camera, Transform};
use plana_world::query::Query;
use plana_world::scene::SCHEMA_VERSION;

use crate::content;

const TOWN: &str = "game://scenes/town.scene.json";
const HOUSES_IN_ROW: usize = 16;
const ROWS: usize = 15;
const HOUSE_M: f64 = 120.0;
const PARTS: usize = 44;

fn uuid(kind: usize, index: usize) -> String {
    let text = format!("{kind:08x}-0000-4000-8000-{index:012x}");
    Uuid::parse(&text).unwrap().to_string()
}
fn numbers(numbers: &[f64]) -> Json {
    Json::from(numbers.iter().copied().map(Json::from).collect::<Vec<_>>())
}

/// A tower with rooms on it, in one color.
fn house(color: &[f64]) -> Json {
    let part = |index: usize| {
        let (x, z) = ((index % 4) as f64, (index / 4 % 4) as f64);
        let transform = if index == 0 {
            json_object! { "position": numbers(&[0.0, 30.0, 0.0]), "scale": numbers(&[30.0, 60.0, 30.0]) }
        } else {
            json_object! {
                "position": numbers(&[x * 7.0 - 10.0, 62.0 + (index / 16) as f64 * 4.0, z * 7.0 - 10.0]),
                "scale": numbers(&[3.0, 4.0, 3.0]),
            }
        };
        json_object! {
            "uuid": uuid(9, index),
            "name": format!("Part {index}"),
            "components": json_object! {
                "Transform": transform,
                "ChildOf": json_object! { "parent": uuid(8, 0) },
                "Mesh": json_object! { "mesh_asset_path": "engine://primitives/box" },
                "MaterialOverride": json_object! { "tint_color": numbers(color) },
            },
        }
    };
    let root = json_object! {
        "uuid": uuid(8, 0),
        "name": "House",
        "components": json_object! { "Transform": Json::object() },
    };
    let parts: Vec<_> = std::iter::once(root).chain((0..PARTS).map(part)).collect();
    json_object! { "schema_version": 5, "entities": Json::from(parts) }
}

fn write_town(game: &Path) {
    std::fs::create_dir_all(game.join("prefabs")).unwrap();
    let colors = [[0.8, 0.1, 0.1, 1.0], [0.1, 0.2, 0.8, 1.0]];
    for (name, color) in ["red", "blue"].iter().zip(colors) {
        let file = game.join(format!("prefabs/{name}.prefab.json"));
        std::fs::write(file, house(&color).to_canonical_text()).unwrap();
    }
    let mut entities = Vec::new();
    for index in 0..HOUSES_IN_ROW * ROWS {
        let (column, row) = (index % HOUSES_IN_ROW, index / HOUSES_IN_ROW);
        let x = (column as f64 - 7.5) * HOUSE_M;
        let place = numbers(&[x, 0.0, -60.0 - row as f64 * HOUSE_M]);
        let color = if (column + row) % 2 == 0 {
            "red"
        } else {
            "blue"
        };
        let prefab = format!("game://prefabs/{color}.prefab.json");
        entities.push(json_object! {
            "uuid": uuid(1, index),
            "name": format!("House {index}"),
            "components": json_object! {
                "Transform": json_object! { "position": place },
                "Prefab": json_object! { "path": prefab },
            },
        });
    }
    let others = [
        (
            "Eye",
            [0.0, 90.0, 0.0],
            json_object! { "Camera": Json::object() },
        ),
        (
            "Sun",
            [0.0; 3],
            json_object! { "DirectionalLight": Json::object() },
        ),
    ];
    for (index, (name, place, mut components)) in others.into_iter().enumerate() {
        components.set("Transform", json_object! { "position": numbers(&place) });
        entities
            .push(json_object! { "uuid": uuid(2, index), "name": name, "components": components });
    }
    let scene = json_object! {
        "schema_version": SCHEMA_VERSION, "scene_name": "town", "entities": Json::from(entities),
    };
    let mut files = FileSystem::default();
    files.mount_folder("game", game, 0, Access::ReadWrite);
    write_scene(&files, TOWN, &scene).unwrap();
}

fn open_town(game: &Path) -> Runtime {
    let mut config = RuntimeConfig {
        asset_cooker: Some(env!("CARGO_BIN_EXE_plana_cooker").into()),
        scene: Some(TOWN.to_owned()),
        hot_reload: false,
        ..RuntimeConfig::default()
    };
    config.files.content_root = Some(content());
    config.files.game_content_root = Some(game.to_owned());
    let repository = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    config.files.executable_folder = repository.join("target/debug");
    config.platform.window.width = 480;
    config.platform.window.height = 270;
    config.graphics.mode = GraphicsMode::Required;
    config.graphics.validation = true;
    config.graphics.cache_folder =
        Some(Path::new(env!("CARGO_TARGET_TMPDIR")).join("graphics_cache"));
    Runtime::new(config, None).unwrap()
}

/// The far meshes in a picture taken now.
fn list_far_meshes(engine: &mut Runtime) -> Vec<String> {
    let scene = engine.picture_scene().unwrap();
    let shapes = scene.objects.iter().map(|object| object.shape);
    let meshes = shapes.filter_map(|shape| match shape {
        ObjectShape::Cooked(mesh) => Some(mesh.text().to_owned()),
        _ => None,
    });
    let far = format!("{TOWN}/far/");
    meshes.filter(|mesh| mesh.starts_with(&far)).collect()
}

fn wait_for_far_view(engine: &mut Runtime) {
    let deadline = Instant::now() + Duration::from_mins(5);
    while list_far_meshes(engine).is_empty() {
        assert!(Instant::now() < deadline, "the far view stays empty");
        engine.step_frames(1).unwrap();
        std::thread::sleep(Duration::from_millis(10));
    }
}

fn look_down_the_street(engine: &mut Runtime, z: f64) -> Picture {
    let view = Transform {
        position: WorldPosition::new(0.0, 90.0, z),
        ..Transform::default()
    };
    engine.draw_settled_picture_from(&view).unwrap()
}

fn move_eye(engine: &mut Runtime, z: f64) {
    let mut eyes = engine.world.split::<Query<(&Camera, &mut Transform)>>();
    for (_, mut place) in &mut eyes {
        place.edit(|place| place.position.z = z);
    }
}

/// How many of a thousand pixels differ in a way that a person sees.
fn differing_per_mille(a: &Picture, b: &Picture) -> usize {
    let pixels = a
        .rgba8
        .as_chunks::<4>()
        .0
        .iter()
        .zip(b.rgba8.as_chunks::<4>().0);
    let differs = pixels.filter(|(a, b)| a.iter().zip(*b).any(|(&a, &b)| a.abs_diff(b) > 24));
    differs.count() * 1000 / (a.rgba8.len() / 4)
}

#[test]
fn a_large_level_looks_whole_from_everywhere_though_most_of_it_is_parked() {
    if !can_tests_draw() {
        return;
    }
    let game = tempfile::tempdir().unwrap();
    write_town(game.path());
    let mut engine = open_town(game.path());
    engine.set_paused(true);
    engine.step_frames(1).unwrap();
    // On the way cells come back, others are parked, and cells take the place of blocks.
    let stops = [0.0, -80.0, -160.0, -400.0, -700.0];
    let whole = stops.map(|z| look_down_the_street(&mut engine, z));

    engine.set_paused(false);
    engine.step_frames(1).unwrap();
    assert!(engine.world.entities().parked_count() > 8_000);
    let empty = look_down_the_street(&mut engine, 0.0);
    assert!(differing_per_mille(&whole[0], &empty) > 100);

    wait_for_far_view(&mut engine);
    let mut seen = HashSet::new();
    for (whole, z) in whole.iter().zip(stops) {
        move_eye(&mut engine, z);
        engine.step_frames(2).unwrap();
        seen.extend(list_far_meshes(&mut engine));
        let far = look_down_the_street(&mut engine, z);
        let differing = differing_per_mille(whole, &far);
        assert!(differing < 10, "{differing} at {z}");
    }
}
