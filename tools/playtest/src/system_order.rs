//! The order in which systems run: written down for review, and shuffled where nothing gives it.

use std::path::Path;

use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::reflect::NamedEnum;
use plana_gameplay::game::Game;
use plana_platform::input::KeyCode;
use plana_runtime::runtime::Runtime;
use plana_world::system::SystemStage;

use crate::{Held, Playtest, game_config};

/// One text per system, "Stage name <- system (why)", sorted: only a changed relation changes the text.
fn describe_order(game: Option<Box<dyn Game>>) -> Vec<String> {
    let outputs = tempfile::tempdir().expect("a folder for saves");
    let mut config = game_config("third_person_sample", outputs.path());
    config.scene = None;
    let mut runtime = Runtime::new(config, game).expect("the engine starts");
    let stages = runtime.systems().inspect();
    let mut texts = Vec::new();
    for &(stage, _) in SystemStage::ALL {
        let describe = |system: &Json| {
            let mut reasons: Vec<String> = system
                .get("RunsAfter")
                .elements()
                .iter()
                .map(|after| {
                    let because = after.str_or("Because", "");
                    format!("\n    <- {} ({because})", after.str_or("System", ""))
                })
                .collect();
            reasons.sort();
            let name = system.str_or("Name", "");
            format!("{stage} {name}{}\n", reasons.concat())
        };
        let systems = stages.get("Stages").get(stage);
        let mut of_stage: Vec<String> = systems.elements().iter().map(describe).collect();
        of_stage.sort();
        texts.append(&mut of_stage);
    }
    texts
}

fn check_reviewed(reviewed: &Path, texts: &[String]) {
    let expected = std::fs::read_to_string(reviewed).unwrap_or_default();
    let actual = texts.concat();
    if expected.replace('\r', "") == actual {
        return;
    }
    let changed = reviewed.with_extension("new.txt");
    std::fs::write(&changed, actual).expect("the order is written");
    panic!(
        "the order of the systems changed: compare {} with {}, and move it over if every change is wanted",
        reviewed.display(),
        changed.display()
    );
}

pub fn check_engine_order(reviewed: impl AsRef<Path>) {
    check_reviewed(reviewed.as_ref(), &describe_order(None));
}

/// Only what the game adds to the order of the engine.
pub fn check_game_order(game: Box<dyn Game>, reviewed: impl AsRef<Path>) {
    let engine = describe_order(None);
    let mut texts = describe_order(Some(game));
    texts.retain(|text| !engine.contains(text));
    check_reviewed(reviewed.as_ref(), &texts);
}

/// Walks, looks, jumps, fires and uses for two seconds after `begin`. A difference means that a system needs an `after`
/// or `before` that it does not declare.
pub fn check_order_does_not_matter(
    game: impl Fn() -> Box<dyn Game>,
    begin: impl Fn(&mut Playtest),
) {
    let ends_in = |shuffle_seed: Option<u64>| {
        let mut play = Playtest::before_first_tick(game(), |_| {});
        play.systems().set_tie_order_seed(shuffle_seed);
        begin(&mut play);
        for keys in [
            &[][..],
            &[KeyCode::Space],
            &[KeyCode::MouseLeft],
            &[KeyCode::KeyE],
        ] {
            let held = Held {
                look_delta: Vec2::new(0.6, -0.1),
                keys,
                ..Held::FORWARD
            };
            play.hold(15, held);
            play.hold(15, Held::FORWARD);
        }
        play.simulation_state_hash()
    };
    let registered = ends_in(None);
    for seed in [1, 2] {
        assert_eq!(ends_in(Some(seed)), registered, "shuffled with seed {seed}");
    }
}
