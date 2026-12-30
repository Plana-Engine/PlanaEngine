//! One picture of each level of the engine and its games, with all that the renderer can do.

use std::sync::{Mutex, MutexGuard, PoisonError};

use first_person_sample::FirstPersonSample;
use plana_core::math::Vec3;
use plana_gameplay::game::Game;
use plana_physics::breakable::BreakRequest;
use plana_playtest::drawn::DrawnScene;
use plana_playtest::pictures::assert_looks_like;
use plana_world::components::Transform;
use showcase::Showcase;
use template_3d::Template3d;
use third_person_sample::ThirdPersonSample;

const SIZE: (u32, u32) = (320, 180);
/// Until weather, fire and water are under way, and the light of the frames before has added up.
const FRAMES: u64 = 8;

/// A large level takes 3 GB, and drawing one keeps all cores busy: no level is drawn while a test holds this.
fn wait_for_other_levels() -> MutexGuard<'static, ()> {
    static LEVEL: Mutex<()> = Mutex::new(());
    LEVEL.lock().unwrap_or_else(PoisonError::into_inner)
}

fn draw_level(scene: &mut DrawnScene, name: &str) {
    let picture = scene.draw_after_frames(FRAMES, |_| {});
    assert_looks_like(&picture, &format!("level_{name}.png"));
}

fn draw_level_of(game: Box<dyn Game>, name: &str, scene: &str, picture: &str) {
    let _alone = wait_for_other_levels();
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
fn showcase_ai() {
    draw_showcase("ai");
}

/// With a hole in the wall and a column that falls.
#[test]
fn showcase_destruction() {
    let _alone = wait_for_other_levels();
    let scene = "game://scenes/destruction.scene.json";
    let Some(mut drawn) = DrawnScene::of_game(Box::new(Showcase), "showcase", scene, SIZE) else {
        return;
    };
    let picture = drawn.draw_after_frames(FRAMES, |scene| {
        for (name, y_m) in [("Wall", 1.3), ("Column", 1.6)] {
            let entity = scene.world.find_by_name(name).expect("the level has it");
            let place = scene.world.expect::<Transform>(entity).position;
            let target = scene.world.entities().make_ref(entity);
            scene.world.send_request(BreakRequest {
                target,
                position: place.translated(Vec3::Y * y_m),
                radius_m: 0.5,
                impulse_ns: Vec3::Z * 6000.0,
            });
        }
    });
    assert_looks_like(&picture, "level_destruction.png");
}

#[test]
fn showcase_escape() {
    draw_showcase("escape");
}

#[test]
fn showcase_escape_outside() {
    draw_showcase("escape/outside");
}

#[test]
fn showcase_interaction() {
    draw_showcase("interaction");
}

#[test]
fn showcase_marsh() {
    draw_showcase("marsh");
}

#[test]
fn showcase_material() {
    draw_showcase("material");
}

#[test]
fn showcase_sequence() {
    draw_showcase("sequence");
}

#[test]
fn showcase_sound() {
    draw_showcase("sound");
}

#[test]
fn showcase_toon() {
    draw_showcase("toon");
}

#[test]
fn showcase_ui() {
    draw_showcase("ui");
}

#[test]
fn first_person_sample_level() {
    draw_sample(Box::new(FirstPersonSample), "first_person_sample");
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
    let _alone = wait_for_other_levels();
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

/// CI draws these beside the others, so that both take about as long (scripts/ci/test.sh).
mod effects {
    use super::draw_showcase;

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
    fn showcase_smoke() {
        draw_showcase("smoke");
    }

    #[test]
    fn showcase_smoke_night() {
        draw_showcase("smoke/night");
    }

    #[test]
    fn showcase_water() {
        draw_showcase("water");
    }

    #[test]
    fn showcase_weather() {
        draw_showcase("weather");
    }
}
