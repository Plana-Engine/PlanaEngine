//! Numbers of how natural each setup of the player's animation moves. None of them fails the test: whether motion looks
//! natural is judged by people.
//!
//! `PLANA_MOTION_VARIANTS_DIR` measures the variants of another folder. `PLANA_MOTION_RESULT_DIR` is where the numbers
//! go (`<id>.metrics.json`) with every tick of the pose (`<id>.trace.json`, which `scripts/capture/motion_trace.py`
//! reads); without it only what the numbers need is played.

use std::collections::BTreeMap;
use std::env;
use std::path::{Path, PathBuf};
use std::thread;

use plana_anim::runtime::AnimatorRuntime;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{DVec3, Vec2};
use plana_core::reflect::NamedEnum;
use plana_physics::character::CharacterMovement;
use plana_world::components::ANIMATION_WRITE;

use super::body::{Body, TRACED_BONES};
use super::measure::{
    Options, Rest, TICK_SEC, measure, time_to_face_sec, time_to_settle_sec, time_to_speed_sec,
    time_to_stop_sec,
};
use super::stick::{BACK, FORWARD, Gait, RIGHT, Stick, WanderingStick, turned_right};
use super::variants::{MotionVariant, committed_folder};
use super::{LANE_START_Z_M, LANE_X_M, start_at};
use crate::session::Session;

const LANE_START: [f64; 3] = [LANE_X_M, 0.05, LANE_START_Z_M];
/// With 10 m of the lane behind the player.
const LANE_MIDDLE: [f64; 3] = [LANE_X_M, 0.05, LANE_START_Z_M - 10.0];

struct Moment {
    value: f64,
    stand_ticks: u64,
    tick: usize,
    animation: String,
}

/// The mean of a number over the times that it was measured, and its worst moment in all of them.
#[derive(Default)]
struct Metric {
    values: Vec<f64>,
    worst: Option<Moment>,
}

impl Metric {
    fn value(&self) -> f64 {
        self.values.iter().sum::<f64>() / self.values.len() as f64
    }
}

/// What the character did after it stood still for `stand_ticks` more ticks, which shifts it against its idle clip.
struct Take {
    name: String,
    stand_ticks: u64,
    bodies: Vec<Body>,
}

struct Recorder {
    session: Session,
    rest: Rest,
    metrics: BTreeMap<String, Metric>,
    /// None when nobody reads them.
    traces: Option<Vec<Json>>,
}

fn rounded(value: f64, decimals: i32) -> f64 {
    let scale = 10.0_f64.powi(decimals);
    (value * scale).round() / scale
}

impl Recorder {
    fn new(variant: &MotionVariant, records_traces: bool) -> Self {
        let mut session = Session::new();
        session.ticks(10);
        start_at(&mut session, LANE_START, 0.0);
        let rest = Rest::of(&Body::read(&session));
        variant.apply(&mut session).unwrap();
        Self {
            session,
            rest,
            metrics: BTreeMap::new(),
            traces: records_traces.then(Vec::new),
        }
    }

    fn start(&mut self, name: impl Into<String>, at: [f64; 3], yaw_deg: f32) -> Take {
        self.start_after(0, name, at, yaw_deg)
    }
    fn start_after(
        &mut self,
        stand_ticks: u64,
        name: impl Into<String>,
        at: [f64; 3],
        yaw_deg: f32,
    ) -> Take {
        let player = self.session.player;
        let world = self.session.world_and_edits().0;
        world.insert_with(&ANIMATION_WRITE, player, AnimatorRuntime::default());
        start_at(&mut self.session, at, yaw_deg);
        self.session.ticks(stand_ticks);
        Take {
            name: name.into(),
            stand_ticks,
            bodies: vec![Body::read(&self.session)],
        }
    }

    /// Returns the index of the first body that shows it.
    fn hold(&mut self, take: &mut Take, stick: Stick) -> usize {
        let first = take.bodies.len();
        for tick in 0..stick.ticks {
            stick.hold_a_tick(&mut self.session, stick.jumps && tick == 0);
            take.bodies.push(Body::read(&self.session));
        }
        first
    }
    fn walk_until(&mut self, take: &mut Take, gait: Gait, is_there: impl Fn(DVec3) -> bool) {
        let step = Stick::toward(FORWARD, gait, 1);
        for _ in 0..600 {
            if is_there(take.bodies[take.bodies.len() - 1].capsule) {
                return;
            }
            self.hold(take, step);
        }
        panic!("{}: the player did not arrive", take.name);
    }

    fn put(&mut self, metric: String, value: f64) {
        self.metrics.entry(metric).or_default().values.push(value);
    }
    /// Measures the bodies from `first` on, under the name of the scenario.
    fn measure(&mut self, scenario: &str, take: &Take, first: usize, options: Options) {
        for measured in measure(&take.bodies, first, &self.rest, options) {
            let name = format!("{scenario}.{}", measured.name);
            let metric = self.metrics.entry(name).or_default();
            metric.values.push(measured.value);
            let is_worse = metric
                .worst
                .as_ref()
                .is_none_or(|worst| measured.value > worst.value);
            if let (true, Some(tick)) = (is_worse, measured.worst_tick) {
                metric.worst = Some(Moment {
                    value: measured.value,
                    stand_ticks: take.stand_ticks,
                    tick,
                    animation: take.bodies[tick].animation.clone(),
                });
            }
        }
    }

    /// `action_tick`: the first tick of the input that the scenario is about; the ones before lead up to it.
    fn trace(&mut self, take: &Take, action_tick: usize) {
        let Some(traces) = &mut self.traces else {
            return;
        };
        let bodies = &take.bodies;
        let list = |of: &dyn Fn(&Body) -> Json| Json::Array(bodies.iter().map(of).collect());
        let points = |of: &dyn Fn(&Body) -> Vec<DVec3>| {
            let points = bodies.iter().flat_map(of);
            let numbers = points.flat_map(|point| [point.x, point.y, point.z]);
            Json::Array(numbers.map(|number| rounded(number, 6).into()).collect())
        };
        traces.push(json_object! {
            "name": take.name.as_str(),
            "start_stand_ticks": take.stand_ticks,
            "action_tick": action_tick as u64,
            "animation": list(&|body| body.animation.as_str().into()),
            "clip": list(&|body| body.motion_clip.map_or(-1, |clip| clip as i64).into()),
            "search_cost": list(&|body| rounded(f64::from(body.search_costs[0].total()), 3).into()),
            "best_cost_parts": list(&|body| {
                let best = &body.search_costs[1];
                json_object! {
                    "pose": best.foot_position + best.foot_velocity + best.hips_velocity,
                    "way": best.trajectory_position,
                    "facing": best.trajectory_direction,
                    "past_way": best.past_trajectory_position + best.past_trajectory_direction,
                    "gait": best.gait_mismatch,
                }
            }),
            "capsule_m": points(&|body| vec![body.capsule]),
            "bones_m": points(&|body| body.traced.to_vec()),
        });
    }

    fn idle(&mut self, stand_ticks: u64) {
        let mut take = self.start_after(stand_ticks, "idle", LANE_START, 0.0);
        let first = self.hold(&mut take, Stick::let_go(180));
        let options = Options {
            is_standing: true,
            ..Options::default()
        };
        self.measure("idle", &take, first, options);
        self.trace(&take, first);
    }

    fn start_and_stop(&mut self, gait: Gait, stand_ticks: u64) {
        let name = gait.name();
        let mut take = self.start_after(stand_ticks, name, LANE_START, 0.0);
        let start = self.hold(&mut take, Stick::toward(FORWARD, gait, 60));
        let steady = self.hold(&mut take, Stick::toward(FORWARD, gait, 180));
        let to_speed_sec = time_to_speed_sec(&take.bodies, start);
        self.put(format!("{name}.start_to_speed_sec"), to_speed_sec);
        self.measure(name, &take, steady, moving(gait));
        self.measure(&format!("{name}_start"), &take, start, moving(gait));

        let stop = self.hold(&mut take, Stick::let_go(120));
        let to_stop_sec = time_to_stop_sec(&take.bodies, stop);
        self.put(format!("{name}_stop.capsule_stop_sec"), to_stop_sec);
        let settle_sec = time_to_settle_sec(&take.bodies, stop, &self.rest);
        self.put(format!("{name}_stop.settle_sec"), settle_sec);
        self.measure(&format!("{name}_stop"), &take, stop, Options::default());
        self.trace(&take, start);
    }

    fn turn(&mut self, name: &str, toward: Vec2, gait: Gait, stand_ticks: u64) {
        let mut take = self.start_after(stand_ticks, name, LANE_MIDDLE, 0.0);
        self.hold(&mut take, Stick::toward(FORWARD, gait, 90));
        let turn = self.hold(&mut take, Stick::toward(toward, gait, 120));
        let to_face_sec = time_to_face_sec(&take.bodies, turn);
        self.put(format!("{name}.body_facing_sec"), to_face_sec);
        self.measure(name, &take, turn, moving(gait));
        self.trace(&take, turn);
    }

    fn jump(&mut self, name: &str, before: Option<Gait>) {
        let mut take = self.start(name, LANE_START, 0.0);
        let mut stick = Stick::let_go(120);
        if let Some(gait) = before {
            stick = Stick::toward(FORWARD, gait, 120);
            self.hold(&mut take, stick);
        }
        stick.jumps = true;
        let jump = self.hold(&mut take, stick);
        let mut pairs = take.bodies[jump..].windows(2);
        let landed = pairs.position(|pair| !pair[0].is_grounded && pair[1].is_grounded);
        let landed = jump + 1 + landed.expect("the player lands");
        self.trace(&take, jump);
        let options = Options {
            leaves_out_float: true,
            ..Options::default()
        };
        self.measure(name, &take, jump, options);
        self.measure(&format!("{name}_landing"), &take, landed, options);
    }

    fn stairs_and_slope(&mut self) {
        const STAIRS_X_M: f64 = -7.0;
        const SLOPE_X_M: f64 = -15.0;
        let up = [
            ("stairs_up_walk", STAIRS_X_M, -1.0, -7.0, Gait::Walk),
            ("stairs_up_sprint", STAIRS_X_M, -1.0, -7.0, Gait::Sprint),
            ("slope20_up_walk", SLOPE_X_M, -6.0, -12.5, Gait::Walk),
        ];
        for (name, x, from_z, to_z, gait) in up {
            let mut take = self.start(name, [x, 0.05, from_z], 0.0);
            self.walk_until(&mut take, gait, |at| at.z <= to_z);
            let height_m = self.session.at().y;
            assert!(height_m > 1.1, "{name}: only {height_m} m up");
            self.measure(name, &take, 1, moving(gait));
            self.trace(&take, 1);
        }
        let down = [
            ("stairs_down_walk", [STAIRS_X_M, 1.25, -7.0], -1.0),
            ("slope20_down_walk", [SLOPE_X_M, 1.55, -13.5], -6.0),
        ];
        for (name, from, to_z) in down {
            let mut take = self.start(name, from, 180.0);
            self.walk_until(&mut take, Gait::Walk, |at| at.z >= to_z);
            self.measure(name, &take, 1, Options::default());
            self.trace(&take, 1);
        }
    }

    /// The starts, turns and speed changes that no number is made of, so that a clip made for one can show its effect.
    fn trace_other_moves(&mut self) {
        let mut moves = Vec::new();
        for gait in Gait::ALL {
            let name = gait.name();
            let ahead = Stick::toward(FORWARD, gait, 90);
            for degrees in [45, 90, 135, 180] {
                let turned = Stick::toward(turned_right(degrees), gait, 120);
                let start = format!("{name}_start{degrees}");
                moves.push((start, Stick::let_go(30), turned));
                let turn = format!("{name}_turn{degrees}");
                if !["walk_turn90", "walk_turn180", "sprint_turn180"].contains(&&*turn) {
                    moves.push((turn, ahead, turned));
                }
            }
            let (change, other) = match gait {
                Gait::Walk => ("walk_to_sprint", Gait::Sprint),
                Gait::Sprint => ("sprint_to_walk", Gait::Walk),
            };
            let onward = Stick::toward(FORWARD, other, 120);
            moves.push((change.to_owned(), ahead, onward));
        }
        for (name, before, after) in moves {
            let mut take = self.start(name, LANE_MIDDLE, 0.0);
            self.hold(&mut take, before);
            let action = self.hold(&mut take, after);
            self.trace(&take, action);
        }
    }

    /// The same input at eight moments of the stride: a turn that looks right at one of them can stumble at another.
    fn trace_stride_phases(&mut self) {
        const PHASES: u64 = 8;
        for (gait, stride_ticks) in [(Gait::Walk, 64), (Gait::Sprint, 42)] {
            let turns = [90, 135, 180].map(|degrees| {
                let stick = Stick::toward(turned_right(degrees), gait, 100);
                (format!("turn{degrees}"), stick)
            });
            let stop = ("stop".to_owned(), Stick::let_go(100));
            for (action, stick) in std::iter::once(stop).chain(turns) {
                for phase in 0..PHASES {
                    let name = format!("{}_{action}_phase{phase}", gait.name());
                    let mut take = self.start(name, LANE_MIDDLE, 0.0);
                    let ticks = 120 + stride_ticks * phase / PHASES;
                    self.hold(&mut take, Stick::toward(FORWARD, gait, ticks));
                    let action_tick = self.hold(&mut take, stick);
                    self.trace(&take, action_tick);
                }
            }
        }
    }

    fn trace_wandering(&mut self) {
        for seed in 1..=12 {
            let mut stick = WanderingStick::new(seed);
            let mut take = self.start(format!("wander{seed}"), WanderingStick::START_M, 0.0);
            let first = self.hold(&mut take, Stick::let_go(1));
            for _ in 0..16 {
                let next = stick.next(self.session.at());
                self.hold(&mut take, next);
            }
            self.trace(&take, first);
        }
    }

    fn play_all(&mut self, variant: &MotionVariant) {
        for stand_ticks in [0, 10, 20] {
            self.idle(stand_ticks);
            for gait in Gait::ALL {
                self.start_and_stop(gait, stand_ticks);
            }
            self.turn("walk_turn90", RIGHT, Gait::Walk, stand_ticks);
            self.turn("walk_turn180", BACK, Gait::Walk, stand_ticks);
            self.turn("sprint_turn180", BACK, Gait::Sprint, stand_ticks);
        }
        if self.traces.is_some() {
            self.trace_other_moves();
            self.trace_wandering();
            self.trace_stride_phases();
        }
        self.jump("jump_stand", None);
        self.jump("jump_walk", Some(Gait::Walk));
        self.jump("jump_sprint", Some(Gait::Sprint));
        if !variant.flat_only {
            self.stairs_and_slope();
        }
    }

    fn print_table(&self, variant: &MotionVariant) {
        let mut table = format!(
            "### Motion quality ({})\n\n| metric | now | worst moment |\n|---|---:|---|\n",
            variant.id
        );
        for (name, metric) in &self.metrics {
            let moment = metric.worst.as_ref().map_or(String::new(), |worst| {
                let time_sec = worst.tick as f64 * TICK_SEC;
                let (stand_ticks, animation) = (worst.stand_ticks, &worst.animation);
                format!("{time_sec:.2} s, stand +{stand_ticks}, {animation}")
            });
            table += &format!("| {name} | {:.3} | {moment} |\n", metric.value());
        }
        println!("{table}");
    }

    fn write(self, variant: &MotionVariant, folder: &Path) {
        let mut values = Json::object();
        let mut moments = Json::object();
        for (name, metric) in &self.metrics {
            values.set(name, rounded(metric.value(), 3));
            if let Some(worst) = &metric.worst {
                let moment = json_object! {
                    "value": rounded(worst.value, 3),
                    "start_stand_ticks": worst.stand_ticks,
                    "tick": worst.tick as u64,
                    "time_sec": rounded(worst.tick as f64 * TICK_SEC, 3),
                    "animation": worst.animation.as_str(),
                };
                moments.set(name, moment);
            }
        }
        let metrics = json_object! {
            "variant": variant.id.as_str(),
            "title": variant.title.as_str(),
            "metrics": values,
            "worst_moments": moments,
        };
        let movement = self.session.get::<CharacterMovement>(self.session.player);
        let trace = json_object! {
            "tick_sec": TICK_SEC,
            "bones": Json::Array(TRACED_BONES.map(|bone| bone.name().into()).to_vec()),
            "controller": json_object! {
                "walk_speed_mps": movement.walk_speed_mps,
                "sprint_speed_mps": movement.sprint_speed_mps,
                "ground_acceleration_mps2": movement.ground_acceleration_mps2,
                "ground_full_speed_sec": movement.ground_full_speed_sec,
                "ground_deceleration_mps2": movement.ground_deceleration_mps2,
                "turn_speed_deg_per_sec": movement.turn_speed_deg_per_sec,
                "ground_turn_friction_per_sec": movement.ground_turn_friction_per_sec,
                "face_before_accelerating": movement.face_before_accelerating,
            },
            "scenarios": Json::Array(self.traces.unwrap_or_default()),
        };
        std::fs::create_dir_all(folder).unwrap();
        let file = |kind: &str| folder.join(format!("{}.{kind}.json", variant.id));
        std::fs::write(file("metrics"), metrics.to_canonical_text()).unwrap();
        std::fs::write(file("trace"), trace.to_compact_text()).unwrap();
    }
}

/// The feet of a sprint leave the ground, which is no fault.
fn moving(gait: Gait) -> Options {
    Options {
        leaves_out_float: gait == Gait::Sprint,
        ..Options::default()
    }
}

#[test]
fn every_motion_variant_is_measured() {
    let folder = env::var_os("PLANA_MOTION_VARIANTS_DIR").map(PathBuf::from);
    let results = env::var_os("PLANA_MOTION_RESULT_DIR").map(PathBuf::from);
    let variants = MotionVariant::read_folder(&folder.unwrap_or_else(committed_folder));
    assert!(!variants.is_empty(), "the folder has no variant");
    let threads = thread::available_parallelism().unwrap().get();
    for variants in variants.chunks(threads) {
        thread::scope(|scope| {
            for variant in variants {
                scope.spawn(|| measure_variant(variant, results.as_deref()));
            }
        });
    }
}

fn measure_variant(variant: &MotionVariant, results: Option<&Path>) {
    let mut recorder = Recorder::new(variant, results.is_some());
    recorder.play_all(variant);
    recorder.print_table(variant);
    if let Some(results) = results {
        recorder.write(variant, results);
    }
}
