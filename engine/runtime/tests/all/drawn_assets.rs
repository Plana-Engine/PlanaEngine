//! What the GPU has of the scenes that are drawn.

use std::time::Duration;

use plana_cooker::material::cook_material_file;
use plana_core::asset_path::PrefabPath;
use plana_core::json_object;
use plana_core::math::WorldPosition;
use plana_platform::platform::PlatformMode;
use plana_runtime::config::HeadlessClock;
use plana_world::components::{Camera, Mesh, Transform, Visibility, VisibilityMode};
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::scene::SCHEMA_VERSION;
use plana_world::system::SystemStage::PrePhysics;

use crate::arena::{ARENA, Disk, Play, at, engine_content, entity, file, write};
use crate::graphics::{color, open, open_with};
use crate::scene_loading::{KIT, LIBRARY, library};

/// A game that holds its first picture until everything is there.
fn open_in_real_time(disk: Disk) -> Option<Play> {
    open_with(disk, PlatformMode::Headless, |config| {
        config.headless_clock = HeadlessClock::RealTime;
        config.files.content_root = Some(engine_content());
    })
}

/// Meshes and textures: in memory, and on the GPU.
fn assets_there(play: &Play) -> [usize; 4] {
    let in_memory = play.assets().inspect();
    let count = |kind: &str| in_memory[kind].as_u64().unwrap() as usize;
    let gpu = play.gpu_asset_counts().unwrap();
    let in_memory = [count("alive_meshes"), count("alive_textures")];
    [in_memory[0], in_memory[1], gpu.meshes, gpu.textures]
}

impl Play {
    fn assets_of_scene(&mut self, scene: &str) -> [usize; 4] {
        self.load_scene(scene).unwrap();
        self.add_camera();
        self.frames(2);
        assets_there(self)
    }
    fn add_camera(&mut self) {
        let camera = self.world.spawn("Eye");
        self.world.insert(camera, Transform::at(0.0, 0.0, 5.0));
        self.world.insert(camera, Camera::default());
    }
}

#[test]
fn a_new_scene_keeps_only_what_it_holds() {
    let Some(mut play) = open(library(), PlatformMode::Headless) else {
        return;
    };
    let full = play.assets_of_scene(LIBRARY);
    assert!(full.iter().all(|&count| count > 0), "{full:?}");
    let empty = play.assets_of_scene(ARENA);
    assert!(
        (0..4).all(|kind| empty[kind] < full[kind]),
        "{empty:?} of {full:?}"
    );
    assert_eq!(play.assets_of_scene(LIBRARY), full);
    assert_eq!(play.assets_of_scene(ARENA), empty);

    // What it does not draw yet stays too.
    play.assets_of_scene(LIBRARY);
    play.load_scene(LIBRARY).unwrap();
    play.add_camera();
    let meshes: Vec<EntityId> = {
        let meshes = play.world.query::<(EntityId, &Mesh)>();
        meshes.iter().map(|(entity, _)| entity).collect()
    };
    assert_ne!(meshes, []);
    for mesh in meshes {
        play.world.insert(
            mesh,
            Visibility {
                value: VisibilityMode::Hidden,
            },
        );
    }
    play.frames(2);
    assert_eq!(assets_there(&play), full);
}

/// Surface code and a material of the game with which a surface shines in one color.
fn write_glow(disk: &Disk, name: &str, nits: &str) -> String {
    let code = format!(
        "import SurfaceMaterial;
public struct CustomSurface : ISurfaceMaterial {{
    public __init() {{}}
    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {{
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.BaseColor = float4(0.0, 0.0, 0.0, 1.0);
        Out.EmissiveNits = {nits};
        return Out;
    }}
}};"
    );
    disk.write(&format!("game/shaders/{name}.slang"), code);
    let material = json_object! { "custom_shader": format!("game://shaders/{name}.slang") };
    let file = format!("materials/{name}.material.json");
    write(&disk.game(), &file, &material);
    let key = format!("game://{file}");
    let game = disk.game();
    cook_material_file(&game.join(&file), &game.join("cooked"), Some(&key), false).unwrap();
    key
}

#[test]
fn surface_code_is_ready_before_the_scene_shows_it() {
    const GLOWING: &str = "game://scenes/glowing.scene.json";
    let disk = library();
    let ball = |material: String, visibility: &str| {
        json_object! {
            "Transform": at(0.0),
            "Mesh": json_object! { "mesh_asset_path": "engine://primitives/sphere" },
            "MaterialOverride": json_object! { "material_asset_path": material },
            "Visibility": json_object! { "value": visibility },
        }
    };
    let green = write_glow(&disk, "green", "float3(0.0, 50000.0, 0.0)");
    let blue = write_glow(&disk, "blue", "float3(0.0, 0.0, 50000.0)");
    let balls = vec![
        entity(20, "First", ball(green, "Inherited")),
        entity(21, "Later", ball(blue, "Hidden")),
    ];
    let scene = file(i64::from(SCHEMA_VERSION), balls);
    write(&disk.game(), "scenes/glowing.scene.json", &scene);
    let Some(mut play) = open_in_real_time(disk) else {
        return;
    };
    play.load_scene(GLOWING).unwrap();
    play.add_camera();
    play.frames_until_shown();
    assert!(play.is_picture_ready());
    let [red, green, blue] = color(&play.draw_picture(false).unwrap(), 0.5, 0.5);
    assert!(green > red.max(blue), "{red} {green} {blue}");

    for (name, value) in [
        ("First", VisibilityMode::Hidden),
        ("Later", VisibilityMode::Visible),
    ] {
        let ball = play.world.find_by_name(name).unwrap();
        play.world.insert(ball, Visibility { value });
    }
    play.frames(1);
    assert!(play.is_picture_ready());
    let [red, green, blue] = color(&play.draw_picture(false).unwrap(), 0.5, 0.5);
    assert!(blue > red.max(green), "{red} {green} {blue}");
}

#[test]
fn the_first_picture_of_a_scene_leaves_nothing_out() {
    let Some(mut play) = open_in_real_time(library()) else {
        return;
    };
    // A slow build machine compiles the shaders on the CPU meanwhile.
    let limit = Duration::from_secs(240);
    let uploads = |play: &Play| play.gpu_asset_counts().unwrap().uploads;
    play.frames_until_shown_within(limit);
    for show_after_sec in [0.0, 10.0] {
        let screen = json_object! { "show_after_sec": show_after_sec, "min_shown_sec": 0.0 };
        play.patch_tuning("loading_screen", &screen).unwrap();
        for scene in [LIBRARY, ARENA] {
            let before = uploads(&play);
            play.load_scene(scene).unwrap();
            play.add_camera();
            play.frames_until_shown_within(limit);
            assert!(play.is_picture_ready());
            let first = uploads(&play);
            assert_eq!(first > before, scene == LIBRARY, "{before} to {first}");
            play.frames(4);
            assert_eq!(uploads(&play), first);
        }
    }
}

#[test]
fn enemies_that_have_been_drawn_bring_nothing_new_to_the_gpu() {
    let disk = library();
    let mesh = json_object! { "mesh_asset_path": format!("{KIT}/mesh_GrayBall") };
    let enemy = json_object! { "Transform": at(0.0), "Mesh": mesh };
    let prefab = file(5, vec![entity(20, "Enemy", enemy)]);
    write(&disk.game(), "prefabs/enemy.prefab.json", &prefab);
    let Some(mut play) = open(disk, PlatformMode::Headless) else {
        return;
    };
    play.systems()
        .add(PrePhysics, |mut places: Query<(&mut Transform, &Mesh)>| {
            for (mut place, _) in &mut places {
                place.edit(|place| place.position.x += 0.01);
            }
        })
        .named("test.drift");
    play.frames(1);
    let uploads = |play: &Play| play.gpu_asset_counts().unwrap().uploads;
    let before = uploads(&play);
    let prefab = PrefabPath::from_text("game://prefabs/enemy.prefab.json");
    for x in 0..4 {
        let place = SpawnOptions::at(WorldPosition::new(f64::from(x), 1.0, 0.0));
        play.world.commands().spawn_prefab(&prefab, place);
    }
    play.frames(5);
    let drawn = uploads(&play);
    assert!(drawn > before);
    play.frames(5);
    assert_eq!(uploads(&play), drawn);
}
