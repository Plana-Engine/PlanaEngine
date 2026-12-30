//! The winter marsh: what feet leave in snow and mud, and what its plants and the weather do with it.

use std::sync::Once;

use plana_core::input::KeyCode;
use plana_core::math::WorldPosition;
use plana_physics::ground_marks::{GroundMark, GroundMarks, MarkShape};
use plana_playtest::Held;
use plana_world::weather::WeatherRuntime;

use crate::on_foot::{OnFoot, SEC};

const AHEAD: Held = Held {
    keys: &[KeyCode::KeyW],
    ..Held::NOTHING
};
const SNOW: (f64, f64) = (-3.0, 8.0);
const MUD: (f64, f64) = (-6.0, -1.5);
const REEDS: (f64, f64) = (0.0, -9.0);

fn start_at((x, z): (f64, f64)) -> OnFoot {
    static COOKED: Once = Once::new();
    COOKED.call_once(|| {
        // Without their meshes the stump and the trunk collide as boxes, wider than they look.
        let colliders = [
            "terrains/marsh.terrain.json",
            "models/marsh_showcase/tree_stump_01/tree_stump_01.gltf",
            "models/marsh_showcase/dead_tree_trunk_02/dead_tree_trunk_02.gltf",
        ];
        plana_playtest::cook_files_of("showcase", &colliders);
    });
    let mut play = OnFoot::start("marsh");
    play.move_character(WorldPosition::new(x, 1.5, z));
    play.ticks(SEC);
    play
}

fn marks(play: &OnFoot) -> &GroundMarks {
    play.shown()
}

fn prints(play: &OnFoot) -> Vec<GroundMark> {
    let marks = marks(play).iter();
    marks
        .filter(|mark| mark.shape != MarkShape::Round)
        .copied()
        .collect()
}

/// Which of the sounds were heard while walking.
fn walk(play: &mut OnFoot, ticks: u64) -> Vec<String> {
    let mut heard = Vec::new();
    for _ in 0..ticks {
        play.hold(1, AHEAD);
        heard.extend(play.heard());
    }
    heard
}

fn has_heard(heard: &[String], sound: &str) -> bool {
    heard.iter().any(|name| name.contains(sound))
}

#[test]
fn feet_leave_prints_in_the_snow_left_and_right_in_turn() {
    // On the uneven ground of the second place the first push slides the foot back.
    for place in [SNOW, (-1.705, 8.0)] {
        let mut play = start_at(place);
        let before = prints(&play).len();
        let heard = walk(&mut play, 3 * SEC);
        let prints = prints(&play);
        let steps = &prints[before..];
        assert!(steps.len() >= 5, "{} steps", steps.len());
        for pair in steps.windows(2) {
            assert_ne!(pair[0].shape, pair[1].shape);
            assert!(pair[1].snow_depth_m > 0.03, "{:?}", pair[1]);
        }
        assert!(has_heard(&heard, "snow_step"), "{heard:?}");
        let coating = marks(&play).coating_of(play.character()).unwrap();
        assert!(coating.snow > 0.3 && coating.mud < 0.1, "{coating:?}");
    }
}

#[test]
fn a_rewind_brings_back_the_same_marks() {
    let mut play = start_at(SNOW);
    // The teleport is not recorded; the next keyframe has its result.
    play.ticks(10 * SEC);
    walk(&mut play, 2 * SEC);
    let (then, hash) = (prints(&play), play.simulation_state_hash());
    let taken_sec = play.rewind_position().length_sec;
    walk(&mut play, 2 * SEC);
    assert!(prints(&play).len() > then.len());

    play.rewind_to(taken_sec).unwrap();
    while play.is_replaying() {
        play.step_frames(1).unwrap();
    }
    assert_eq!(prints(&play), then);
    assert_eq!(play.simulation_state_hash(), hash);
}

#[test]
fn mud_sounds_and_sticks_and_lies_free_of_snow() {
    let mut play = start_at(MUD);
    let heard = walk(&mut play, SEC);
    let last = *prints(&play).last().unwrap();
    assert!(last.mud_depth_m > 0.01, "{last:?}");
    assert!(last.snow_depth_m < 0.02, "{last:?}");
    assert!(has_heard(&heard, "mud_step"), "{heard:?}");
    assert!(marks(&play).coating_of(play.character()).unwrap().mud > 0.1);
}

#[test]
fn reeds_rustle_only_while_somebody_goes_through_them() {
    let mut play = start_at(REEDS);
    play.ticks(SEC);
    assert!(!has_heard(&play.heard(), "plant_rustle"));
    let heard = walk(&mut play, 2 * SEC);
    assert!(has_heard(&heard, "plant_rustle"), "{heard:?}");
    let pushes = marks(&play).plant_pushes();
    assert!(pushes.len() > 5);
    assert!(pushes.windows(2).any(|pair| pair[0].to == pair[1].from));
}

#[test]
fn new_snow_covers_the_marks() {
    let mut play = start_at(SNOW);
    walk(&mut play, SEC);
    let mark = *prints(&play).last().unwrap();
    let left_m = |play: &OnFoot| {
        let weather = play.world.query::<&WeatherRuntime>();
        mark.snow_depth_m - (weather.first().unwrap().fallen_snow_m - mark.fallen_snow_m)
    };
    assert!(left_m(&play) > 0.0);
    // The weather of the level goes round in this time and snows in it.
    play.ticks(300 * SEC);
    assert!(left_m(&play) <= 0.0, "{} m", left_m(&play));
}
