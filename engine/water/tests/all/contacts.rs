use std::rc::Rc;

use plana_core::asset_path::PrefabPath;
use plana_core::math::Vec2;
use plana_platform::files::MemoryFiles;
use plana_water::components::{StillWater, WaterSplash};
use plana_water::contacts::{WaterContacts, WaterStep};
use plana_world::components::{Mesh, Transform};

use crate::{Game, assert_near};

const FLOATING_BALL_KG: f32 = 30.0;
const SPLASH: &str = r#"{"SchemaVersion": 5, "Entities": [
    {"Uuid": "5b0f7a3c-1d2e-4f60-8a91-0c3d5e7f9b24", "Name": "Splash", "Components": {
        "Transform": {}, "Mesh": {"MeshAssetPath": "engine://primitives/box"}}}]}"#;

/// Water 30 m deep whose splashes are meshes.
fn pool(min_drop_speed_mps: f32) -> Game {
    let mut game = Game::new();
    let files = MemoryFiles::default();
    files.set("game://prefabs/splash.prefab.json", SPLASH);
    game.world.prefabs.files = Some(Rc::new(files));
    let water = StillWater {
        half_extents_xz_m: Vec2::splat(4.0),
        depth_m: 30.0,
    };
    let pool = game.spawn("Pool", [0.0; 3], water);
    let splash = WaterSplash {
        prefab: Some(PrefabPath::new("game://prefabs/splash.prefab.json")),
        min_drop_speed_mps,
    };
    game.world.insert(pool, splash);
    game
}

fn latest_step(game: &Game) -> &WaterStep {
    let contacts = game.world.resource::<WaterContacts>().unwrap();
    contacts.recent_steps.back().unwrap()
}

fn count_splashes(game: &Game) -> usize {
    game.world.query::<&Mesh>().iter().count()
}

#[test]
fn a_body_pushes_water_only_while_it_moves_through_the_surface() {
    let mut game = pool(1.0);
    game.spawn_ball([1.0, 1.0, 0.0], FLOATING_BALL_KG);
    game.spawn_ball([20.0, 0.1, 0.0], FLOATING_BALL_KG);
    game.tick(1);
    assert!(latest_step(&game).contacts.is_empty());

    for _ in 0..60 {
        game.tick(1);
        if !latest_step(&game).contacts.is_empty() {
            break;
        }
    }
    let [contact] = latest_step(&game).contacts[..] else {
        panic!("{:?}", latest_step(&game));
    };
    assert_near(contact.center.x, 1.0, 0.01);
    assert_near(contact.surface_y, 0.0, 0.0);
    assert_near(contact.half_width_m.into(), 0.25, 0.01);
    assert_near(contact.half_height_m.into(), 0.25, 0.01);
    assert!(contact.moved_m.y < -0.03);

    game.tick(1800);
    assert!(latest_step(&game).contacts.is_empty());
    let contacts = game.world.resource::<WaterContacts>().unwrap();
    assert_eq!(contacts.recent_steps.len(), WaterContacts::MAX_STEPS);
}

#[test]
fn a_body_that_drops_into_water_splashes_once_and_one_that_is_lowered_in_does_not() {
    for (height_m, splashes) in [(1.5, 1), (0.3, 0)] {
        let mut game = pool(2.0);
        game.spawn_ball([0.0, height_m, 0.0], FLOATING_BALL_KG);
        game.tick(300);
        assert_eq!(count_splashes(&game), splashes, "from {height_m} m");
    }
}

#[test]
fn the_limbs_of_a_ragdoll_make_waves_and_it_splashes_once() {
    let mut game = pool(0.3);
    game.spawn_floor();
    // Knee-deep.
    let pool = game.world.find_by_name("Pool").unwrap();
    game.world.insert(pool, Transform::at(0.0, 0.5, 0.0));
    let fallen = game.spawn_character([0.0; 3]);
    game.tick(12);
    assert_eq!(count_splashes(&game), 0);
    game.let_fall(fallen);
    let mut most_contacts = 0;
    for _ in 0..120 {
        game.tick(1);
        most_contacts = most_contacts.max(latest_step(&game).contacts.len());
    }
    assert!(most_contacts >= 4, "{most_contacts}");
    assert_eq!(count_splashes(&game), 1);
}
