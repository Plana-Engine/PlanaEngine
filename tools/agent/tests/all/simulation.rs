//! Commands that move game time.

use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};

use plana_agent::EditSource;
use plana_agent::EditorCommands;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::World;
use serde_json::{Value, json};
use third_person_sample::ThirdPersonSample;

use crate::yard::{MOVER, Yard, count, text};

const NOBODY: &str = "00000000-0000-4000-8000-00000000dead";

#[test]
fn a_paused_game_holds_its_time() {
    let mut yard = Yard::plain();
    let is_held = |yard: &Yard| yard.world().resource::<FixedTime>().unwrap().is_paused();
    yard.agent_runs("sim_set_paused", json!({ "paused": true }));
    assert!(yard.runtime().is_paused());
    yard.step(3);
    assert!(is_held(&yard));
    yard.agent_runs("sim_set_paused", json!({ "paused": false }));
    yard.step(1);
    assert!(!is_held(&yard));
}

#[test]
fn the_play_speed_changes_the_length_of_a_tick() {
    let mut yard = Yard::with_mover();
    let slow = yard.run("sim_set_speed", json!({ "speed": 0.5 }));
    assert_eq!(slow["speed"], 0.5);
    assert_eq!(slow["previous_speed"], 1.0);
    yard.run("sim_step", json!({ "frames": 60 }));
    assert!((yard.x_of(MOVER) - 0.5).abs() < 1e-3);

    // One tick per frame without a window, so no more than normal speed.
    yard.run("sim_set_speed", json!({ "speed": 2.0 }));
    yard.run("sim_step", json!({ "frames": 60 }));
    assert!((yard.x_of(MOVER) - 1.5).abs() < 1e-3);
    let state = yard.run("engine_state", json!({}));
    assert_eq!(state["play_speed"], 2.0);

    yard.refusal("sim_set_speed", json!({ "speed": 10.0 }));
    yard.refusal("sim_set_speed", json!({}));
    assert_eq!(yard.runtime().play_speed(), 2.0);
}

#[test]
fn bad_input_is_refused_before_any_frame_runs() {
    let mut yard = Yard::plain();
    let before = yard.runtime().stats().frames;
    let mut refusal = |input: Value| yard.refusal("sim_step", json!({ "inputs": [input] }));

    let unknown = refusal(json!({ "keys": ["NotAKey"] }));
    assert!(unknown.contains("'NotAKey'"), "{unknown}");
    assert!(unknown.contains("KeyW, Space, MouseLeft"), "{unknown}");
    let close = refusal(json!({ "keys": ["w"] }));
    assert!(close.contains("did you mean 'KeyW'?"), "{close}");
    let axis = refusal(json!({ "axes": { "no_such_axis": 1.0 } }));
    assert!(axis.starts_with("inputs.axes: "), "{axis}");
    for name in ["move_axis", "look_delta"] {
        let endless = refusal(json!({ name: [0.0, 1.0e300] }));
        let told = format!("{name}: expected finite [x, y] numeric array");
        assert!(endless.ends_with(&told), "{endless}");
    }

    let too_many = vec![json!({ "repeat": 10000 }); 11];
    let refused = yard.refusal("sim_step", json!({ "inputs": too_many }));
    assert!(refused.contains("safety cap (100000)"), "{refused}");
    let second = json!({ "inputs": [{}, { "no_such_key": 1 }] });
    let refused = yard.refusal("sim_step", second);
    assert!(refused.contains("inputs: element 1"), "{refused}");
    assert!(refused.contains("no_such_key"), "{refused}");
    let number = json!({ "observe": { "entities": [5] } });
    let refused = yard.refusal("sim_step", number);
    assert!(refused.contains("entities: element 0"), "{refused}");
    assert_eq!(yard.runtime().stats().frames, before);
}

#[test]
fn a_step_runs_as_many_frames_as_its_inputs_hold() {
    let mut yard = Yard::with_mover();
    yard.run("sim_set_paused", json!({ "paused": true }));
    let inputs = json!([{ "repeat": 60 }]);
    let too_few = json!({ "frames": 10, "inputs": inputs });
    let refused = yard.refusal("sim_step", too_few);
    assert!(refused.contains("'inputs' hold 60 frames"), "{refused}");
    assert_eq!(yard.runtime().pending_steps(), 0);

    for (params, frames) in [(json!({ "inputs": inputs }), 60), (json!({}), 1)] {
        let step = yard.run("sim_step", params);
        assert_eq!(step["frames_executed"], frames);
        assert_eq!(step["paused_ticks_stepped"], frames);
    }
    assert!((yard.x_of(MOVER) - 61.0 / 60.0).abs() < 1e-3);
}

#[test]
fn an_agent_steps_a_paused_game_while_another_does() {
    let mut yard = Yard::with_mover();
    yard.run("sim_set_paused", json!({ "paused": true }));
    let engine = yard.commands().handle();
    let other = std::thread::spawn(move || {
        let wait = tokio::runtime::Builder::new_current_thread().build();
        wait.unwrap()
            .block_on(engine.run(|commands: &mut EditorCommands| {
                let source = EditSource::agent("other");
                let frames = plana_core::json_object! { "frames": 5 };
                let step = commands.invoke("sim_step", &frames, &source).unwrap();
                step["paused_ticks_stepped"].as_u64()
            }))
    });
    let mut stepped = 0;
    while !other.is_finished() {
        let step = yard.run("sim_step", json!({ "frames": 60 }));
        stepped += step["paused_ticks_stepped"].as_u64().unwrap();
    }
    assert_eq!(other.join().unwrap(), Some(Some(5)));
    assert_eq!(yard.runtime().tick(), stepped);
    assert_eq!(yard.runtime().pending_steps(), 0);
}

#[test]
fn a_step_whose_frame_fails_says_why() {
    let mut yard = Yard::plain();
    let itself = "test.after_itself";
    let systems = yard.runtime_mut().systems();
    systems
        .add(SystemStage::Physics, |_: &mut World| {})
        .named(itself)
        .after(itself);
    let refused = yard.refusal("sim_step", json!({ "frames": 1 }));
    assert!(refused.contains(itself), "{refused}");
}

#[test]
fn an_observation_reports_each_part_that_failed() {
    let mut yard = Yard::plain();
    let observe = json!({
        "entities": [NOBODY], "engine_state": ["no_such_part"],
        "query": { "with_components": [1] }, "capture": true,
    });
    let step = yard.run("sim_step", json!({ "frames": 1, "observe": observe }));
    let seen = &step["observe"];
    assert!(seen["entities"][0]["error"].is_string());
    let part = text(&seen["engine_state"]["no_such_part"]["error"]);
    assert!(part.contains("'no_such_part' (known: all, "), "{part}");
    assert!(text(&seen["query"]["error"]).contains("with_components"));
    assert!(seen["capture"]["error"].is_string());
}

#[test]
fn the_person_stops_a_long_step_and_the_next_one_runs() {
    let mut yard = Yard::with_prefabs();
    let engine = yard.commands().handle();
    let is_stopped = Arc::new(AtomicBool::new(false));
    let person = std::thread::spawn({
        let is_stopped = is_stopped.clone();
        move || {
            let wait = tokio::runtime::Builder::new_current_thread().build();
            let wait = wait.unwrap();
            while !is_stopped.load(Ordering::Relaxed) {
                let stop = |commands: &mut EditorCommands| {
                    if commands.runtime().stats().frames > 3 {
                        commands.stop_running_command();
                    }
                };
                if wait.block_on(engine.run(stop)).is_none() {
                    return;
                }
            }
        }
    });
    let refused = yard.agent_refusal("sim_step", json!({ "frames": 100_000 }));
    is_stopped.store(true, Ordering::Relaxed);
    assert!(refused.contains("stopped"), "{refused}");
    assert_eq!(yard.runtime().pending_steps(), 0);
    // Answers what the person still asks.
    while !person.is_finished() {
        yard.commands_mut().step_frame().unwrap();
    }
    person.join().unwrap();

    let next = yard.agent_runs("sim_step", json!({ "frames": 5 }));
    assert_eq!(next["frames_executed"], 5);
}

#[test]
fn an_agent_plays_a_game_by_the_names_of_its_actions() {
    let mut yard = Yard::with_prefabs();
    yard.close();
    let game = concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/../../samples/third_person_sample/content"
    );
    yard.open_with(Some(Box::new(ThirdPersonSample)), |config| {
        config.files.game_content_root = Some(game.into());
        config.scene = Some("game://scenes/third_person_sample.scene.json".to_owned());
    });
    yard.step(1);
    let state = yard.agent_runs("engine_state", json!({ "part": "game" }));
    assert_eq!(state["active"], "third_person_sample");

    let player = yard.uuid_of("PlayerMannequin");
    let position = |yard: &Yard| {
        let place = yard
            .world()
            .expect::<plana_world::components::Transform>(yard.entity(&player));
        place.position
    };
    let start = position(&yard);
    let frames = yard.runtime().stats().frames;
    let unknown = json!({ "frames": 10, "inputs": [{ "actions": ["teleport"] }] });
    let refused = yard.agent_refusal("sim_step", unknown);
    assert!(refused.contains("sprint"), "{refused}");
    assert_eq!(yard.runtime().stats().frames, frames);

    let step = yard.agent_runs(
        "sim_step",
        json!({
            "frames": 120,
            "inputs": [
                { "repeat": 5 }, { "actions": ["jump"] }, { "repeat": 24 },
                { "move_axis": [-1.0, 0.0], "repeat": 90 },
            ],
            "observe": {
                "query": { "with_components": ["CharacterMovement"] }, "input": true,
                "entities": [player, NOBODY], "engine_state": ["physics"],
            },
        }),
    );
    assert_eq!(step["frames_executed"], 120);
    assert_eq!(step["resolved_inputs"]["actions"]["jump"], "Default");
    let seen = &step["observe"];
    assert_eq!(seen["query"]["entities"][0]["name"], "PlayerMannequin");
    assert_eq!(seen["input"]["active_context"], "Default");
    assert_eq!(count(&seen["entities"]), 2);
    assert_eq!(seen["entities"][0]["name"], "PlayerMannequin");
    assert!(seen["entities"][1]["error"].is_string());
    assert!(seen["engine_state"]["physics"].is_object());
    assert!(position(&yard).offset_from(start).length() > 1.0);
}
