//! One picture of each level of the engine and its games, with all that the renderer can do.

use first_person_sample::FirstPersonSample;
use horror_sample::HorrorSample;
use horror_sample::flow::HorrorState;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::Game;
use plana_gameplay::game_state::GameStateChangeRequest;
use plana_gameplay::ui::UiActionRequest;
use plana_playtest::drawn::DrawnScene;
use plana_playtest::pictures::assert_looks_like;
use showcase::Showcase;
use showcase::toon_showcase::toon_stage::ToonStage;
use template_3d::Template3d;
use third_person_sample::ThirdPersonSample;

const SIZE: (u32, u32) = (320, 180);
/// Until weather, fire and water are under way, and the light of the frames before has added up.
const FRAMES: u64 = 8;

fn draw_level(scene: &mut DrawnScene, name: &str) {
    let picture = scene.draw_after_frames(FRAMES, |_| {});
    assert_looks_like(&picture, &format!("level_{name}.png"));
}

fn draw_level_of(game: Box<dyn Game>, name: &str, scene: &str, picture: &str) {
    let path = format!("game://scenes/{scene}.scene.json");
    if let Some(mut drawn) = DrawnScene::of_game(game, name, &path, SIZE) {
        draw_level(&mut drawn, picture);
    }
}

fn draw_showcase(level: &str) {
    draw_level_of(
        Box::new(Showcase),
        "showcase",
        level,
        &level.replace('/', "_"),
    );
}

fn draw_sample(game: Box<dyn Game>, name: &str) {
    draw_level_of(game, name, name, name);
}

#[test]
fn showcase_campfire() {
    draw_showcase("campfire");
}

#[test]
fn showcase_explosion() {
    draw_showcase("explosion");
}

#[test]
fn showcase_explosion_night() {
    draw_showcase("explosion/night");
}

#[test]
fn showcase_magic() {
    draw_showcase("magic");
}

#[test]
fn showcase_material() {
    draw_showcase("material");
}

#[test]
fn showcase_smoke() {
    draw_showcase("smoke");
}

#[test]
fn showcase_smoke_night() {
    draw_showcase("smoke/night");
}

#[test]
fn showcase_toon() {
    draw_showcase("toon");
}

/// Hair throws its shadow on the face and lets the eyes through.
#[test]
fn showcase_toon_eyes() {
    let path = "game://scenes/toon.scene.json";
    let Some(mut scene) = DrawnScene::of_game(Box::new(Showcase), "showcase", path, SIZE) else {
        return;
    };
    let picture = scene.draw_after_frames(FRAMES, |play| {
        let stages = play.world.query::<&ToonStage>();
        let views = &stages.first().expect("the level has a stage").views;
        let eyes = views.iter().position(|view| view.name.text() == "eyes");
        let view = eyes.expect("the level shows the eyes") as u32;
        play.world.send_request(UiActionRequest {
            action: StringId::new("toon_showcase.choose_view"),
            row: Some(UiRowPlace {
                list: StringId::default(),
                item: view,
            }),
            ..UiActionRequest::default()
        });
    });
    assert_looks_like(&picture, "level_toon_eyes.png");
}

#[test]
fn showcase_ui() {
    draw_showcase("ui");
}

#[test]
fn showcase_water() {
    draw_showcase("water");
}

#[test]
fn showcase_weather() {
    draw_showcase("weather");
}

#[test]
fn first_person_sample_level() {
    draw_sample(Box::new(FirstPersonSample), "first_person_sample");
}

#[test]
fn horror_sample_level() {
    let path = "game://scenes/horror_sample.scene.json";
    let game = Box::new(HorrorSample);
    let Some(mut scene) = DrawnScene::of_game(game, "horror_sample", path, SIZE) else {
        return;
    };
    let picture = scene.draw_after_frames(FRAMES, |play| {
        let start = GameStateChangeRequest::to(HorrorState::Playing);
        play.world.send_request(start);
    });
    assert_looks_like(&picture, "level_horror_sample.png");
}

#[test]
fn third_person_sample_level() {
    draw_sample(Box::new(ThirdPersonSample), "third_person_sample");
}

#[test]
fn template_3d_level() {
    draw_level_of(Box::new(Template3d), "template_3d", "main", "template_3d");
}

#[test]
fn scenes_of_the_engine() {
    let path = |name| format!("engine://scenes/{name}.scene.json");
    let names = ["default_sandbox", "lookdev_indoor", "lookdev_materials"];
    let Some(mut scene) = DrawnScene::open(&path(names[0]), SIZE) else {
        return;
    };
    for name in names {
        scene.load_scene(&path(name)).unwrap();
        draw_level(&mut scene, name);
    }
}
