//! The toon level.

use plana_anim::components::{Expression, SkinnedMesh};
use plana_anim::runtime::SkinnedMeshRuntime;
use plana_core::angle::Degrees;
use plana_core::math::Quat;
use plana_world::components::{DirectionalLight, Environment, Exposure, Mesh, Transform};
use showcase::toon_showcase::toon_camera::ToonCamera;
use showcase::toon_showcase::toon_looks::ToonLooks;
use showcase::toon_showcase::toon_looks_view_model::ToonLooksViewModel;

use crate::Level;

fn sun_rotation(level: &Level) -> Quat {
    let suns = level.world.query::<(&DirectionalLight, &Transform)>();
    suns.first().expect("the level has a sun").1.rotation
}

fn is_near(value: f32, wanted: f32) -> bool {
    (value - wanted).abs() < 0.01
}

#[test]
fn the_toon_level_opens_its_screen_without_an_error() {
    let level = Level::start("toon");
    assert_eq!(
        level.open_screens(),
        ["game://ui/toon_showcase/toon_showcase.ui.json"]
    );
    level.check_open_screens().unwrap();
}

#[test]
fn the_toon_level_lights_the_character_as_chosen() {
    let mut level = Level::start("toon");
    let looks = level.only::<ToonLooks>().clone();
    for (index, light) in (0..).zip(&looks.lights) {
        level.press_item("toon_looks.choose_light", index);
        assert!(level.view::<ToonLooksViewModel>().lights[index as usize].selected);
        let rays = level.only::<DirectionalLight>();
        assert_eq!(rays.illuminance_lux, light.illuminance_lux);
        let sky = level.only::<Environment>();
        assert_eq!(sky.sky_texture_path, light.sky_texture_path);
        assert_eq!(level.only::<Exposure>().ev100, light.ev100);
    }

    let before = sun_rotation(&level);
    level.slide("toon_looks.turn_light", 90.0);
    let turned = before.dot(sun_rotation(&level)).abs().min(1.0).acos() * 2.0;
    assert!((turned.to_degrees() - 90.0).abs() < 0.1, "{turned}");
    level.press_item("toon_looks.choose_light", 0);
    assert_eq!(level.view::<ToonLooksViewModel>().light_turn, Degrees(0.0));
}

#[test]
fn the_toon_level_films_the_character_in_the_chosen_mood_and_pose() {
    let mut level = Level::start("toon");
    let looks = level.only::<ToonLooks>().clone();
    let last = looks.views.len() - 1;
    level.press_item("toon_looks.choose_view", last as u32);
    level.ticks(180);
    let filming = level.only::<ToonCamera>();
    let way = filming.eye - looks.views[last].eye * filming.view_scale;
    assert!(way.length() < 0.01, "{way:?}");

    for (index, mood) in (0..).zip(&looks.moods) {
        level.press_item("toon_looks.choose_mood", index);
        level.ticks(180);
        let face = level.only::<Expression>();
        assert!(is_near(face.pupil_scale, mood.pupil_scale));
        assert!(is_near(
            face.eye_catchlight_strength,
            mood.eye_catchlight_strength
        ));
        assert!(is_near(
            face.eye_tremble_strength,
            mood.eye_tremble_strength
        ));
    }

    let mut last_pose = Vec::new();
    for (index, pose) in (0..).zip(&looks.poses) {
        level.press_item("toon_looks.choose_pose", index);
        level.ticks(60);
        let now = &level.only::<SkinnedMeshRuntime>().model_matrices;
        assert_ne!(*now, last_pose, "{}", pose.name);
        last_pose.clone_from(now);
    }
}

#[test]
fn every_cooked_character_can_stand_in_the_toon_level() {
    let on_stage = |level: &Level| {
        let characters = level.world.query::<(&SkinnedMesh, &Mesh)>();
        let (_, mesh) = characters.first().expect("a character stands there");
        mesh.mesh_asset_path.as_deref().unwrap().to_owned()
    };
    let mut level = Level::start("toon");
    level.ticks(2);
    assert!(on_stage(&level).contains("/toon_2a7."));
    for name in ["avatar_flora", "toon_2a7"] {
        let characters = &level.view::<ToonLooksViewModel>().characters;
        let index = characters.iter().position(|model| model.name == name);
        let index = index.expect("the list has every cooked character");
        level.press_item("toon_looks.choose_character", index as u32);
        level.ticks(5);
        assert!(on_stage(&level).contains(&format!("/{name}.")));
        assert!(level.view::<ToonLooksViewModel>().characters[index].selected);
        let scale = level.only::<ToonCamera>().view_scale;
        if name == "toon_2a7" {
            assert!((scale - 1.0).abs() < 0.02, "{scale}");
        } else {
            assert!(scale > 1.03, "{scale}");
        }
    }
}
