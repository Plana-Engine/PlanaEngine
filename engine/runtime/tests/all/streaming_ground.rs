//! A square kilometer of ground with a road, which comes and goes with the cells around the hero.

use plana_cooker::terrain::cook_terrain_file;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec3, WorldPosition};
use plana_physics::components::Collider;
use plana_physics::queries::{Physics, Raycast};
use plana_physics::surface::SurfaceType;
use plana_pictures::file::save_gray16_png;
use plana_runtime::config::InputRecording;
use plana_world::components::{Mesh, Transform};
use plana_world::scene::SCHEMA_VERSION;

use crate::arena::{Disk, Hero, Play, file, write};
use crate::streaming::{FAST_MPS, OTHER, at, entity, frames_for, uuid};

const CELLS: u32 = 256;
const CELL_M: f32 = 4.0;
const GROUND: &str = "game://terrains/hills.terrain.json";

fn height_m(x: f32, z: f32) -> f32 {
    20.0 + 12.0 * (x * 0.02).sin() * (z * 0.015).cos()
}

/// The road goes from North to South past the hero, 20 m to the East.
fn write_hills(disk: &Disk) {
    let road = json_object! {
        "material_asset_path": "engine://asphalt",
        "points": Json::from([-500.0, 500.0].map(|z| {
            json_object! { "position_xz_m": Json::from(vec![Json::from(20.0), Json::from(z)]) }
        }).to_vec()),
    };
    let description = json_object! {
        "cell_size_m": CELL_M, "lowest_m": 0.0, "highest_m": 40.0,
        "layers": Json::from(vec![json_object! { "material_asset_path": "engine://grass" }]),
        "roads": Json::from(vec![road]),
    };
    write(&disk.game(), "terrains/hills.terrain.json", &description);
    let place = |corner: u32| (corner as f32 - CELLS as f32 * 0.5) * CELL_M;
    let heights = (0..=CELLS).flat_map(|z| {
        (0..=CELLS).map(move |x| (height_m(place(x), place(z)) / 40.0 * 65535.0) as u16)
    });
    let folder = disk.game().join("terrains");
    let heights: Vec<u16> = heights.collect();
    save_gray16_png(
        &folder.join("hills.terrain.heights.png"),
        CELLS + 1,
        &heights,
    )
    .unwrap();
    let source = folder.join("hills.terrain.json");
    cook_terrain_file(&source, &disk.game().join("cooked"), Some(GROUND), false).unwrap();

    let entities = vec![
        entity(
            uuid(OTHER, 0),
            "Start",
            json_object! { "Transform": at(0.0, 0.0, 400.0), "PlayerStart": Json::object() },
        ),
        entity(
            uuid(OTHER, 1),
            "Hills",
            json_object! {
                "Transform": Json::object(),
                "Mesh": json_object! { "mesh_asset_path": GROUND },
                "Collider": json_object! {
                    "shape": "StaticTriangleMesh", "mesh_asset_path": GROUND, "surface": "Dirt",
                },
            },
        ),
        entity(
            uuid(OTHER, 2),
            "Grass",
            json_object! {
                "Transform": Json::object(),
                "Mesh": json_object! { "mesh_asset_path": "engine://primitives/box" },
                "GroundCover": json_object! {
                    "size_m": Json::from(vec![Json::from(1000.0), Json::from(1000.0)]), "spacing_m": 2.0,
                },
            },
        ),
    ];
    let mut scene = file(SCHEMA_VERSION.into(), entities);
    scene.set("scene_name", "arena");
    write(&disk.game(), "scenes/arena.scene.json", &scene);
}

fn play_hills() -> Play {
    let disk = Disk::new();
    write_hills(&disk);
    let mut play = Play::on(disk, |config| {
        config.input_recording = InputRecording::InputAndKeyframes;
    });
    play.set_speed(FAST_MPS);
    play
}

/// How high the ground is, and what it is made of.
fn ground_at(play: &Play, x: f64, z: f64) -> Option<(f64, SurfaceType)> {
    let physics = Physics::of(&play.world).unwrap();
    let hit = physics.raycast_closest(&Raycast {
        origin: WorldPosition::new(x, 100.0, z),
        direction: Vec3::NEG_Y,
        max_distance_m: 200.0,
        ..Raycast::default()
    })?;
    Some((hit.position.y, hit.surface))
}

fn hero_z(play: &Play) -> f64 {
    let heroes = play.world.query::<(&Hero, &Transform)>();
    heroes.iter().next().unwrap().1.position.z
}

#[test]
fn the_ground_of_a_large_level_is_there_only_around_the_player() {
    let mut play = play_hills();
    play.frames(1);
    let terrain_pieces = |play: &Play| {
        let pieces = play.world.query::<(&Mesh, &Collider)>();
        pieces.iter().count()
    };
    assert!(play.world.entities().parked_count() > 100);
    for _ in 0..frames_for(800.0) {
        play.input(0.0, 1.0);
        play.frames(1);
        let z = hero_z(&play);
        for (x, z) in [(3.0, z), (-150.0, z - 150.0), (150.0, z + 100.0)] {
            if z.abs() > 500.0 {
                continue;
            }
            let (height, surface) = ground_at(&play, x, z).unwrap();
            let expected = f64::from(height_m(x as f32, z as f32));
            assert!(
                (height - expected).abs() < 0.3,
                "{height} {expected} at {x} {z}"
            );
            assert_eq!(surface, SurfaceType::Dirt);
        }
        if z.abs() < 490.0 {
            assert_eq!(ground_at(&play, 20.0, z).unwrap().1, SurfaceType::Asphalt);
        }
    }
    assert!(
        (40..150).contains(&terrain_pieces(&play)),
        "{}",
        terrain_pieces(&play)
    );
}
