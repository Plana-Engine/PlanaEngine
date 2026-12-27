//! What the GPU has of the scenes that are drawn.

use plana_asset::material::Material;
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
    let in_memory = [count("AliveMeshes"), count("AliveTextures")];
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

#[test]
fn the_first_picture_of_a_scene_is_drawn_with_its_own_surface_code() {
    const GLOWING: &str = "game://scenes/glowing.scene.json";
    const MATERIAL: &str = "game://materials/glow";
    let disk = library();
    let code = "import SurfaceMaterial;
public struct CustomSurface : ISurfaceMaterial {
    public __init() {}
    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.BaseColor = float4(0.0, 0.0, 0.0, 1.0);
        Out.EmissiveNits = float3(0.0, 50000.0, 0.0);
        return Out;
    }
};";
    disk.write("game/shaders/Glow.slang", code);
    let ball = json_object! {
        "Transform": at(0.0),
        "Mesh": json_object! { "MeshAssetPath": "engine://primitives/sphere" },
        "MaterialOverride": json_object! { "MaterialAssetPath": MATERIAL },
    };
    let scene = file(i64::from(SCHEMA_VERSION), vec![entity(20, "Ball", ball)]);
    write(&disk.game(), "scenes/glowing.scene.json", &scene);
    let Some(mut play) = open_in_real_time(disk) else {
        return;
    };
    let material = Material {
        custom_shader: Some("game://shaders/Glow.slang".to_owned()),
        ..Material::default()
    };
    let _in_use = play.assets().add_made(MATERIAL, material);
    play.load_scene(GLOWING).unwrap();
    play.add_camera();
    play.frames_until_shown();
    assert!(play.is_picture_ready());
    let [red, green, blue] = color(&play.draw_picture(false).unwrap(), 0.5, 0.5);
    assert!(green > red.max(blue), "{red} {green} {blue}");
}

#[test]
fn the_first_picture_of_a_scene_leaves_nothing_out() {
    let Some(mut play) = open_in_real_time(library()) else {
        return;
    };
    let uploads = |play: &Play| play.gpu_asset_counts().unwrap().uploads;
    play.frames_until_shown();
    for show_after_sec in [0.0, 10.0] {
        let screen = json_object! { "ShowAfterSec": show_after_sec, "MinShownSec": 0.0 };
        play.patch_tuning("loading_screen", &screen).unwrap();
        for scene in [LIBRARY, ARENA] {
            let before = uploads(&play);
            play.load_scene(scene).unwrap();
            play.add_camera();
            play.frames_until_shown();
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
    let mesh = json_object! { "MeshAssetPath": format!("{KIT}/mesh_1") };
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
