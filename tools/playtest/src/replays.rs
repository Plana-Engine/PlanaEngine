//! A recorded play comes out the same whatever the rate at which the replay is drawn.

use std::collections::{BTreeMap, BTreeSet};

use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_gameplay::game::Game;
use plana_runtime::config::{HeadlessClock, RuntimeConfig};
use plana_runtime::runtime::find_state_differences;

use crate::{Held, Playtest};

const COMPARED_EVERY_TICKS: u64 = 15;

/// The state of the play after some of its ticks.
type States = BTreeMap<u64, (String, Json)>;

fn start(game: Box<dyn Game>, scene: Option<&str>, clock: HeadlessClock) -> Playtest {
    Playtest::before_first_tick(game, |config: &mut RuntimeConfig| {
        config.headless_clock = clock;
        if let Some(scene) = scene {
            config.scene = Some(scene.into());
        }
    })
}

/// A play in which the player does a bit of everything the games know.
fn play_around(play: &mut Playtest) -> States {
    const KEYS: [&[KeyCode]; 8] = [
        &[KeyCode::MouseLeft],
        &[KeyCode::KeyE, KeyCode::MouseLeft],
        &[KeyCode::MouseRight, KeyCode::MouseLeft],
        &[KeyCode::LeftShift],
        &[KeyCode::MouseLeft, KeyCode::Space],
        &[KeyCode::KeyC],
        &[KeyCode::MouseLeft],
        &[KeyCode::KeyR],
    ];
    let mut states = States::new();
    for (step, keys) in KEYS.into_iter().enumerate() {
        let turn = [-1.0, 0.0, 1.0][step % 3];
        let held = Held {
            stick: Vec2::new(turn * 0.5, 1.0),
            look_delta: Vec2::new(turn * 3.0, 0.5),
            pointer: Some(Vec2::new(640.0 + turn * 100.0, 330.0)),
            keys,
        };
        for held in [held, Held::NOTHING] {
            for _ in 0..30 {
                hold_until_next_tick(play, held);
                note_state(play, &mut states);
            }
        }
    }
    states
}

fn hold_until_next_tick(play: &mut Playtest, held: Held) {
    let tick = play.tick();
    play.hold_for_frame(held);
    while play.tick() == tick {
        play.hold_for_frame(Held {
            look_delta: Vec2::ZERO,
            ..held
        });
    }
}

fn note_state(play: &Playtest, states: &mut States) {
    let tick = play.tick();
    if tick.is_multiple_of(COMPARED_EVERY_TICKS) {
        states
            .entry(tick)
            .or_insert_with(|| play.simulation_state());
    }
}

fn watch(play: &mut Playtest) -> States {
    let mut states = States::new();
    while play.is_replaying() {
        play.step_frames(1).expect("a frame runs");
        note_state(play, &mut states);
    }
    states
}

/// Records the start of a scene, the first one of the game for `None`, and plays the recordings at other frame rates.
pub fn assert_replays_are_equal_at_every_frame_rate(
    new_game: impl Fn() -> Box<dyn Game>,
    scene: Option<&str>,
) {
    let rate = |frames_per_sec: f64| HeadlessClock::FrameSec(1.0 / frames_per_sec);
    let cases = [
        (rate(60.0), vec![rate(30.0), rate(144.0), rate(240.0)]),
        (rate(144.0), vec![rate(60.0), HeadlessClock::RealTime]),
        (HeadlessClock::RealTime, vec![rate(60.0)]),
    ];
    for (recorded_clock, replay_clocks) in cases {
        let mut play = start(new_game(), scene, recorded_clock);
        let recorded_states = play_around(&mut play);
        let recording = play.build_replay().expect("the play was recorded");
        drop(play);
        let different: BTreeSet<_> = recorded_states.values().map(|(hash, _)| hash).collect();
        // A level at rest looks the same for a while, and once more after it started over.
        let (different, all) = (different.len(), recorded_states.len());
        assert!(
            different * 4 >= all * 3,
            "{different} of {all} states differ"
        );

        for clock in replay_clocks {
            let what = format!("recorded with {recorded_clock:?}, replayed with {clock:?}");
            let mut replay = start(new_game(), scene, clock);
            let started = replay.start_replay(&recording, None);
            let warnings = started.expect("the replay starts").warnings;
            assert_eq!(warnings, Vec::<String>::new(), "{what}");
            let states = watch(&mut replay);
            for (tick, (hash, state)) in &states {
                let recorded = recorded_states.get(tick);
                if let Some((_, recorded)) = recorded.filter(|(recorded, _)| recorded != hash) {
                    let (count, first) = find_state_differences(recorded, state, 10);
                    let first: Vec<_> = first.iter().map(ToString::to_string).collect();
                    let first = first.join("\n");
                    panic!(
                        "{what}: at tick {tick} {count} fields differ, the first ones are\n{first}"
                    );
                }
            }
            let ended = replay.inspect_replay();
            let matches = &ended["result"]["matches"];
            assert_eq!(matches, &Json::from(true), "{what}");
        }
    }
}
