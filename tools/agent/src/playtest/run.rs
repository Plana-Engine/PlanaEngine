//! Plays a scenario and writes the report about it.

use std::rc::Rc;
use std::time::Instant;

use plana_core::error::{Error, Result, ResultContext as _};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec3, WorldPosition};
use plana_runtime::runtime::Runtime;
use plana_world::scene::edits::SceneEditSet;

use super::player_view::{PlayerView, find_position};
use super::scenario::{Action, Check, HeldInput, Scenario, Step, Target, find_at_pointer};
use crate::editor_commands::CommandOrigin;
use crate::{EditSource, EditorCommands};

/// How often to steer and press repeated actions. Conditions are checked every tick.
const STEER_SEC: f64 = 0.1;

/// What a check found, and whether that is what it wants.
struct Found {
    actual: Json,
    is_met: bool,
}

enum StepEnd {
    Reached,
    TimeIsUp,
}

/// Of the slowest, in the report.
const MOST_SYSTEMS: usize = 5;

struct StartingScene {
    path: String,
    edits: Rc<SceneEditSet>,
}

impl StartingScene {
    fn for_scenario(runtime: &Runtime, scenario: &Scenario, runs: u32) -> Result<Option<Self>> {
        let path = match scenario.scene.as_deref() {
            Some(path) => path,
            None if runs <= 1 => return Ok(None),
            None => runtime.scene_path().ok_or_else(|| Error::refused(
                "playtest_run with runs > 1 needs a loaded scene or a scenario 'scene' to reload between runs",
            ))?,
        };
        let edits = runtime
            .unsaved_scenes()
            .into_iter()
            .find(|pending| pending.path == Some(path))
            .map(|pending| pending.edits.clone())
            .unwrap_or_default();
        Ok(Some(Self {
            path: path.to_owned(),
            edits: Rc::new(edits),
        }))
    }
}

struct Run<'a> {
    commands: &'a mut EditorCommands,
    source: EditSource,
    scenario: &'a Scenario,
    start: Option<StartingScene>,
    tick_sec: f64,
    frames: u64,
    ticks: u64,
}

/// One run of the scenario.
struct Played {
    report: Json,
    frames: u64,
    ticks: u64,
    alive_entities: usize,
}

impl Played {
    fn passed(&self) -> bool {
        self.report["passed"].as_bool() == Some(true)
    }
}

fn describe_frame_budget(runtime: &Runtime) -> Json {
    let times = runtime.frame_times();
    let config = runtime.config();
    json_object! {
        "target_frame_ms": config.fixed_frame_sec().unwrap_or_default() * 1000.0,
        "long_frame_threshold_ms": runtime.long_frame_ms(),
        "timed_frames": times.frames.count,
        "long_frames": times.long_frames,
        "average_frame_ms": times.frames.average_ms(),
        "p95_frame_ms": times.recent_percentile_ms(0.95),
        "p99_frame_ms": times.recent_percentile_ms(0.99),
        "max_frame_ms": times.frames.max_ms,
        "tick_budget_ms": config.tick_sec() * 1000.0,
        "average_tick_ms": times.ticks.average_ms(),
        "max_tick_ms": times.ticks.max_ms,
        "dropped_sim_time_sec": runtime.stats().dropped_sec,
    }
}

impl Run<'_> {
    fn call(&mut self, tool: &str, params: &Json) -> Result<Json> {
        let answer = self
            .commands
            .invoke_from(tool, params, &self.source, CommandOrigin::Playtest);
        answer.context(tool)
    }

    fn ticks_for(&self, duration_sec: f64) -> u64 {
        // Whole ticks that a rounding error puts a hair above their number stay that number.
        ((duration_sec / self.tick_sec - 1e-9).ceil() as u64).max(1)
    }

    fn advance(&mut self, input: Json) -> Result<()> {
        let runtime = self.commands.runtime();
        let scene = runtime.scene_generation();
        let edits = runtime.scene_edits().record_count();
        let step = json_object! { "frames": 1, "inputs": vec![input] };
        if self.call("sim_step", &step)?["frames_executed"].as_u64() == Some(0) {
            return Err(Error::refused("the engine is closing"));
        }
        self.frames += 1;
        let runtime = self.commands.runtime();
        let ticks = runtime.stats().last_frame_ticks;
        self.ticks += u64::from(ticks);
        if runtime.scene_generation() == scene && runtime.scene_edits().record_count() != edits {
            return Err(Error::refused(
                "the scene was edited during a tick, stopping the playtest to keep those edits",
            ));
        }
        if ticks != 1 {
            return Err(Error::refused(format!(
                "playtest needed one tick but the frame ran {ticks}"
            )));
        }
        self.check_fail_if()
    }

    /// Looks every tick. Only the first tick of each interval takes new steering and repeated presses.
    fn hold_until(
        &mut self,
        held: &HeldInput,
        limit_sec: f64,
        mut look: impl FnMut(&mut Self, Option<&mut Json>) -> Result<bool>,
    ) -> Result<StepEnd> {
        let interval = self.ticks_for(STEER_SEC);
        let limit = self.ticks_for(limit_sec);
        for elapsed in 0..=limit {
            let steer = elapsed.is_multiple_of(interval) || elapsed == limit;
            let mut frame = steer.then(|| held.first_frame());
            if look(self, frame.as_mut())? {
                return Ok(StepEnd::Reached);
            }
            if elapsed < limit {
                self.advance(frame.unwrap_or_else(|| held.input.clone()))?;
            }
        }
        Ok(StepEnd::TimeIsUp)
    }

    fn evaluate(&mut self, check: &Check) -> Result<Found> {
        let answer = self.call(&check.tool, &check.params)?;
        let Some(actual) = check.find_actual(&answer) else {
            let message = format!("{check}: the path names nothing in the result");
            return Err(Error::not_found(message));
        };
        let is_met = check.is_met(&actual);
        Ok(Found { actual, is_met })
    }

    fn check_fail_if(&mut self) -> Result<()> {
        for (index, check) in self.scenario.fail_if.iter().enumerate() {
            let found = self.evaluate(check)?;
            if found.is_met {
                let actual = found.actual.to_compact_text();
                let message = format!("fail_if[{index}] is true ({check} is {actual})");
                return Err(Error::refused(message));
            }
        }
        Ok(())
    }

    fn look_at(&mut self, target: &Target) -> Result<()> {
        let world = &self.commands.runtime().world;
        let point = find_position(world, target)?;
        let view = PlayerView::read(world)?;
        let look = view.look_along(point.offset_from(view.eye).as_vec3());
        self.advance(json_object! { "look_delta": look })
    }

    fn move_to(
        &mut self,
        target: &Target,
        held: &HeldInput,
        within_m: f32,
        max_sec: f64,
    ) -> Result<()> {
        let mut distance_m = 0.0;
        let mut feet = WorldPosition::default();
        let end = self.hold_until(held, max_sec, |run, frame| {
            let Some(frame) = frame else { return Ok(false) };
            let world = &run.commands.runtime().world;
            let point = find_position(world, target)?;
            let view = PlayerView::read(world)?;
            let toward = point.offset_from(view.feet).as_vec3();
            let toward = Vec3::new(toward.x, 0.0, toward.z);
            distance_m = toward.length();
            feet = view.feet;
            frame.set("look_delta", view.turn_along(toward));
            Ok(distance_m <= within_m)
        })?;
        match end {
            StepEnd::Reached => Ok(()),
            StepEnd::TimeIsUp => Err(Error::refused(format!(
                "did not get within {within_m} m in {max_sec} s: still {distance_m:.2} m away, at \
                 [{:.2}, {:.2}, {:.2}]",
                feet.x, feet.y, feet.z
            ))),
        }
    }

    fn wait_until(&mut self, check: &Check, held: &HeldInput, max_sec: f64) -> Result<Json> {
        let mut actual = Json::Null;
        let end = self.hold_until(held, max_sec, |run, _| {
            let found = run.evaluate(check)?;
            actual = found.actual;
            Ok(found.is_met)
        })?;
        match end {
            StepEnd::Reached => Ok(actual),
            StepEnd::TimeIsUp => {
                let actual = actual.to_compact_text();
                Err(Error::refused(format!(
                    "{check} stayed {actual} for {max_sec} s"
                )))
            }
        }
    }

    /// Returns what the step read, for the report.
    fn run_action(&mut self, action: &Action) -> Result<Option<Json>> {
        match action {
            Action::Step { duration_sec, held } => {
                self.hold_until(held, *duration_sec, |_, _| Ok(false))?;
                Ok(None)
            }
            Action::MoveTo {
                target,
                held,
                within_m,
                max_sec,
            } => self
                .move_to(target, held, *within_m, *max_sec)
                .map(|()| None),
            Action::LookAt(target) => self.look_at(target).map(|()| None),
            Action::WaitUntil {
                check,
                held,
                max_sec,
            } => self.wait_until(check, held, *max_sec).map(Some),
            Action::Check(check) => {
                let found = self.evaluate(check)?;
                if found.is_met {
                    return Ok(Some(found.actual));
                }
                Err(Error::refused(format!(
                    "{check} is {}, wanted {} {}",
                    found.actual.to_compact_text(),
                    check.compare.name(),
                    check.compare.value().to_compact_text()
                )))
            }
            Action::Call { tool, params, path } => {
                let answer = self.call(tool, params)?;
                let Some(path) = path else {
                    return Ok(None);
                };
                let Some(actual) = find_at_pointer(&answer, path) else {
                    let message = format!("{tool} {path}: the path names nothing in the result");
                    return Err(Error::not_found(message));
                };
                Ok(Some(actual.clone()))
            }
        }
    }

    fn run_step(&mut self, index: usize, step: &Step) -> (Json, Result<()>) {
        let ticks_before = self.ticks;
        let done = self.run_action(&step.action);
        let (actual, done) = match done {
            Ok(actual) if self.ticks == ticks_before => (actual, self.check_fail_if()),
            Ok(actual) => (actual, Ok(())),
            Err(error) => (None, Err(error)),
        };
        let mut entry = json_object! {
            "step": index,
            "do": step.action.name(),
            "ok": done.is_ok(),
            "sim_sec": (self.ticks - ticks_before) as f64 * self.tick_sec,
        };
        if let Some(label) = &step.label {
            entry.set("label", label.as_str());
        }
        if let Some(actual) = actual {
            entry.set("actual", actual);
        }
        if let Err(error) = &done {
            entry.set("reason", error.message.as_str());
        }
        (entry, done)
    }

    /// The entry of the report, and whether the check holds.
    fn check_goal(&mut self, check: &Check) -> (Json, bool) {
        let found = self.evaluate(check);
        let is_met = found.as_ref().is_ok_and(|found| found.is_met);
        let mut entry = json_object! {
            "tool": check.tool.as_str(), "path": check.path.as_str(), "ok": is_met,
        };
        entry.set(check.compare.name(), check.compare.value());
        match found {
            Ok(found) => entry.set("actual", found.actual),
            Err(error) => {
                entry.set("actual", Json::Null);
                entry.set("reason", error.message);
            }
        }
        (entry, is_met)
    }

    fn play_once(&mut self) -> Played {
        self.frames = 0;
        self.ticks = 0;
        let start = Instant::now();
        let scenario = self.scenario;
        let mut failure = self.start.as_ref().and_then(|scene| {
            let origin = CommandOrigin::PlaytestStart(scene.edits.clone());
            let params = json_object! { "path": scene.path.as_str() };
            let loaded = self
                .commands
                .invoke_from("scene_load", &params, &self.source, origin);
            let reason = loaded.context("scene_load").err()?.message;
            Some(json_object! { "step": 0, "reason": reason })
        });
        let runtime = self.commands.runtime();
        let started = failure.is_none();
        let start_scene = runtime.scene_path().map(str::to_owned);
        let unsaved = runtime.scene_edits().len();
        let mut steps = Vec::new();
        for (index, step) in scenario.steps.iter().enumerate() {
            if failure.is_some() {
                break;
            }
            self.commands.runtime().ask_for_details();
            let (entry, done) = self.run_step(index, step);
            steps.push(entry);
            let reason = done.err().map(|error| error.message);
            failure = reason.map(|reason| json_object! { "step": index, "reason": reason });
        }
        let checked: Vec<_> = scenario
            .goal
            .iter()
            .filter(|_| started)
            .map(|goal| self.check_goal(goal))
            .collect();
        if failure.is_none() && checked.iter().any(|(_, is_met)| !is_met) {
            let reason = "the steps ran but the goal was not reached";
            failure = Some(json_object! { "reason": reason });
        }
        let goal: Vec<_> = checked.into_iter().map(|(entry, _)| entry).collect();
        let alive_entities = self.commands.runtime().world.entities().count_with_parked();
        let mut report = json_object! {
            "title": scenario.title.as_str(),
            "passed": failure.is_none(),
            "frames": self.frames,
            "sim_sec": self.ticks as f64 * self.tick_sec,
            "wall_sec": start.elapsed().as_secs_f64(),
            "alive_entities": alive_entities,
            "steps": steps,
            "goal": goal,
        };
        if started {
            report.set("scene", start_scene);
            report.set("unsaved_scene_edit_entities", unsaved);
        }
        if let Some(failure) = failure {
            report.set("failure", failure);
        }
        let runtime = self.commands.runtime();
        report.set("frame_budget", describe_frame_budget(runtime));
        report.set("performance", runtime.inspect_performance(MOST_SYSTEMS));
        Played {
            report,
            frames: self.frames,
            ticks: self.ticks,
            alive_entities,
        }
    }

    /// Plays the scenario over and over in the same process, to see whether every run passes and leaves as many entities.
    fn soak(&mut self, runs: u32) -> Json {
        let start = Instant::now();
        let first = self.play_once();
        let baseline = first.alive_entities;
        let mut is_stable = true;
        let mut total_frames = 0;
        let mut total_ticks = 0;
        let mut passed_runs = 0;
        let mut summaries = Vec::new();
        let mut last = first;
        loop {
            total_frames += last.frames;
            total_ticks += last.ticks;
            is_stable &= last.alive_entities == baseline;
            let mut summary = json_object! { "run": summaries.len() + 1 };
            for key in [
                "passed",
                "scene",
                "unsaved_scene_edit_entities",
                "frames",
                "sim_sec",
                "wall_sec",
                "alive_entities",
                "failure",
            ] {
                if let Some(value) = last.report.get(key) {
                    summary.set(key, value.clone());
                }
            }
            summaries.push(summary);
            if !last.passed() {
                break;
            }
            passed_runs += 1;
            if passed_runs == runs {
                break;
            }
            last = self.play_once();
        }
        let alive_entities = last.alive_entities;
        let mut report = last.report;
        report.set("passed", passed_runs == runs && is_stable);
        report.set("frames", total_frames);
        report.set("sim_sec", total_ticks as f64 * self.tick_sec);
        report.set("wall_sec", start.elapsed().as_secs_f64());
        if !is_stable && !report.contains("failure") {
            let reason = format!(
                "soak alive_entities drifted from {baseline} after run 1 to {alive_entities}"
            );
            report.set("failure", json_object! { "reason": reason });
        }
        let soak = json_object! {
            "runs_requested": runs,
            "runs_completed": summaries.len(),
            "runs_passed": passed_runs,
            "entity_count_stable": is_stable,
            "baseline_alive_entities": baseline,
            "final_alive_entities": alive_entities,
            "runs": summaries,
        };
        report.set("soak", soak);
        report
    }
}

/// The report about the scenario, played `runs` times.
pub fn play(commands: &mut EditorCommands, scenario: &Scenario, runs: u32) -> Result<Json> {
    let runtime = commands.runtime();
    runtime.validate_play_content(scenario.scene.as_deref().or_else(|| runtime.scene_path()))?;
    let mut run = Run {
        start: StartingScene::for_scenario(commands.runtime(), scenario, runs)?,
        source: commands.source().clone(),
        tick_sec: commands.runtime().config().tick_sec(),
        commands,
        scenario,
        frames: 0,
        ticks: 0,
    };
    if runs <= 1 {
        return Ok(run.play_once().report);
    }
    Ok(run.soak(runs))
}
