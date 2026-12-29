//! A game that is played, saved, loaded, edited, rewound and replayed in random order.

use std::collections::BTreeMap;

use plana_core::asset_path::ScenePath;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_core::random::RandomStream;
use plana_core::random_plays::check_random_plays;
use plana_core::string_id::StringId;
use plana_gameplay::game_state::SceneLoadRequest;
use plana_gameplay::save_game::{DeleteSaveRequest, LoadGameRequest, SaveGameRequest};
use plana_world::components::Transform;

use crate::arena::{ARENA, CAVE, CRATE, Hero, Play, TICK_SEC};

const SLOTS: [&str; 2] = ["auto", "one"];

#[derive(Clone, Debug)]
enum Step {
    Walk {
        ticks: u64,
        stick: Vec2,
    },
    Save {
        slot: &'static str,
    },
    Load {
        slot: &'static str,
    },
    Delete {
        slot: &'static str,
    },
    Scene {
        path: &'static str,
    },
    State {
        next: &'static str,
    },
    Speed {
        mps: f64,
    },
    MoveCrate {
        x: f64,
    },
    /// To this part of what was played since the scene was loaded.
    Rewind {
        part: f64,
    },
    Replay,
}

fn make_steps(random: &mut RandomStream) -> Vec<Step> {
    let mut step = || {
        let mut index = |count: usize| random.next_i32_in(0, count as i32 - 1) as usize;
        let (kind, slot) = (index(14), SLOTS[index(2)]);
        let ticks = 1 + index(90) as u64;
        let is_first = index(2) == 0;
        let mut within = |low, high| random.next_f32_in(low, high);
        match kind {
            0..5 => Step::Walk {
                ticks,
                stick: Vec2::new(within(-1.0, 1.0), within(-1.0, 1.0)),
            },
            5 => Step::Save { slot },
            6 => Step::Load { slot },
            7 => Step::Delete { slot },
            8 => Step::Scene {
                path: if is_first { ARENA } else { CAVE },
            },
            9 => Step::State {
                next: if is_first { "First" } else { "Second" },
            },
            10 => Step::Speed {
                mps: within(1.0, 9.0).into(),
            },
            11 => Step::MoveCrate {
                x: within(-9.0, 9.0).into(),
            },
            12 => Step::Rewind {
                part: within(0.0, 1.0).into(),
            },
            _ => Step::Replay,
        }
    };
    (0..25).map(|_| step()).collect()
}

/// What a save keeps.
#[derive(Clone, Debug, PartialEq)]
struct Kept {
    scene: Option<String>,
    state: String,
    sparks: u32,
    crate_x: Option<f64>,
    /// How far each hero walked, and where it is.
    heroes: Vec<(u32, f64, f64)>,
}

struct Session {
    play: Play,
    saves: BTreeMap<&'static str, Kept>,
    /// The state after each tick since the scene was loaded.
    hashes: BTreeMap<u64, String>,
    /// Someone edited the scene while it was played, which a replay leaves out.
    is_edited: bool,
}

impl Session {
    fn new() -> Self {
        let mut session = Self {
            play: Play::new(),
            saves: BTreeMap::new(),
            hashes: BTreeMap::new(),
            is_edited: false,
        };
        // What is asked for before the first tick is part of the start, to which a rewind can go back.
        session.rest();
        session
    }

    fn kept(&self) -> Kept {
        let play = &self.play;
        let heroes = play.world.query::<(&Hero, &Transform)>();
        let has_crate = play.entity(CRATE).is_some();
        Kept {
            scene: play.scene_path().map(str::to_owned),
            state: play.state(),
            sparks: play.score(),
            crate_x: has_crate.then(|| play.x_of(CRATE)),
            heroes: (heroes.iter())
                .map(|(hero, at)| (hero.steps, at.position.x, at.position.z))
                .collect(),
        }
    }

    fn played_ticks(&self) -> u64 {
        (self.play.rewind_position().current_sec / TICK_SEC).round() as u64
    }

    fn tick(&mut self, stick: Vec2) {
        let before = self.played_ticks();
        self.play.input(stick.x, stick.y);
        self.play.frames(1);
        let now = self.played_ticks();
        // A scene was loaded.
        self.is_edited &= now > before;
        self.hashes.split_off(&now);
        let hash = self.play.simulation_state_hash();
        self.hashes.insert(now, hash);
    }

    fn rest(&mut self) {
        self.tick(Vec2::ZERO);
    }

    fn play(&mut self, step: &Step) {
        let id = StringId::new;
        match *step {
            Step::Walk { ticks, stick } => (0..ticks).for_each(|_| self.tick(stick)),
            Step::Save { slot } => {
                (self.play.world).send_request(SaveGameRequest { slot: id(slot) });
                self.rest();
                self.saves.insert(slot, self.kept());
            }
            Step::Load { slot } => {
                self.play
                    .world
                    .send_request(LoadGameRequest { slot: id(slot) });
                self.rest();
                self.rest();
                if let Some(kept) = self.saves.get(slot) {
                    assert_eq!(self.kept(), *kept, "loaded from the slot {slot}");
                }
            }
            Step::Delete { slot } => {
                (self.play.world).send_request(DeleteSaveRequest { slot: id(slot) });
                self.rest();
                self.saves.remove(slot);
            }
            Step::Scene { path } => {
                self.play.world.send_request(SceneLoadRequest {
                    path: Some(ScenePath::from_text(path)),
                    ..SceneLoadRequest::default()
                });
                self.rest();
                assert_eq!(self.play.scene_path(), Some(path));
                self.rest();
            }
            Step::State { next } => {
                let asked = json_object! { "next": next };
                (self.play)
                    .send_recorded_request("GameStateChangeRequest", &asked)
                    .unwrap();
                self.rest();
                assert_eq!(self.play.state(), next);
            }
            Step::Speed { mps } => self.play.set_speed(mps),
            Step::MoveCrate { x } => {
                if self.play.entity(CRATE).is_some() {
                    self.play.edit_x(CRATE, x);
                    self.is_edited = true;
                }
            }
            Step::Rewind { part } => self.rewind(part),
            Step::Replay => self.replay(),
        }
    }

    fn rewind(&mut self, part: f64) {
        let ticks = (part * self.played_ticks() as f64).round() as u64;
        let crate_x = self.kept().crate_x;
        self.play.rewind(ticks as f64 * TICK_SEC);
        assert_eq!(self.played_ticks(), ticks);
        assert_eq!(self.kept().crate_x, crate_x, "only an edit moves it");
        let first_time = self.hashes.get(&ticks).filter(|_| !self.is_edited);
        if let Some(first_time) = first_time {
            assert_eq!(
                self.play.simulation_state_hash(),
                *first_time,
                "after a rewind to tick {ticks}"
            );
        }
        self.play.set_paused(false);
        self.rest();
    }

    fn replay(&mut self) {
        if self.is_edited {
            return;
        }
        let hash = self.play.simulation_state_hash();
        let recording = self.play.build_replay().unwrap();
        self.play.start_replay(&recording, None).unwrap();
        self.play.watch();
        let result = self.play.inspect_replay()["result"].to_canonical_text();
        assert_eq!(self.play.matches_recording(), Some(true), "{result}");
        assert_eq!(self.play.simulation_state_hash(), hash, "after a replay");
        self.play.set_paused(false);
    }
}

#[test]
fn a_game_loads_what_it_saved_and_rewinds_to_what_was() {
    check_random_plays(12, make_steps, |steps| {
        let mut session = Session::new();
        steps.iter().for_each(|step| session.play(step));
    });
}
