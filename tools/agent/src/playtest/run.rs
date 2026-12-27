//! Plays a scenario and writes the report about it.

use std::time::Instant;

use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec3, WorldPosition};
use plana_runtime::runtime::Runtime;

use super::player_view::{PlayerView, find_position};
use super::scenario::{Action, Check, HeldInput, Scenario, Step, Target};
use crate::world_editor::refused;
use crate::{EditSource, EditorCommands};

/// How often a step looks at the world again: to steer, and to see whether it is over.
const LOOK_AGAIN_SEC: f64 = 0.1;

/// What a check found, and whether that is what it wants.
struct Found {
    actual: Json,
    is_met: bool,
}

enum StepEnd {
    Reached,
    TimeIsUp,
}

struct Run<'a> {
    commands: &'a mut EditorCommands,
    source: EditSource,
    scenario: &'a Scenario,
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
        self.report.get("Passed").as_bool() == Some(true)
    }
}

fn number_at(root: &Json, group: &str, key: &str) -> Json {
    let number = root.get(group).get(key);
    if number.is_null() {
        Json::from(0.0)
    } else {
        number.clone()
    }
}

fn describe_frame_budget(performance: &Json, frame_sec: Option<f64>) -> Json {
    let frame = |key| number_at(performance, "FrameWallTimeMs", key);
    let tick = |key| number_at(performance, "Ticks", key);
    json_object! {
        "TargetFrameMs": frame_sec.unwrap_or(0.0) * 1000.0,
        "LongFrameThresholdMs": frame("LongFrameThresholdMs"),
        "TimedFrames": frame("TimedFrames"),
        "LongFrames": frame("LongFrames"),
        "AverageFrameMs": frame("AvgMs"),
        "P95FrameMs": frame("RecentP95Ms"),
        "P99FrameMs": frame("RecentP99Ms"),
        "MaxFrameMs": frame("MaxMs"),
        "TickBudgetMs": tick("TickBudgetMs"),
        "AverageTickMs": tick("AvgTickMs"),
        "MaxTickMs": tick("MaxTickMs"),
        "DroppedSimTimeSec": tick("DroppedSimTimeSec"),
    }
}

impl Run<'_> {
    fn call(&mut self, tool: &str, params: &Json) -> Result<Json> {
        let answer = self.commands.invoke(tool, params, &self.source);
        answer.context(tool)
    }

    fn ticks_for(&self, duration_sec: f64) -> u64 {
        // Whole ticks that a rounding error puts a hair above their number stay that number.
        ((duration_sec / self.tick_sec - 1e-9).ceil() as u64).max(1)
    }

    /// The first frame can press what the others only hold. Counts ticks, because how many a frame runs depends on the
    /// clock and on whether the simulation is paused.
    fn advance(&mut self, ticks: u64, first_frame: Json, held: &Json) -> Result<()> {
        let end = self.ticks + ticks;
        let mut input = first_frame;
        while self.ticks < end {
            let step = json_object! { "Frames": 1, "Inputs": vec![input] };
            if self.call("sim_step", &step)?.get("FramesExecuted").as_u64() == Some(0) {
                return Err(refused("the engine is closing"));
            }
            self.frames += 1;
            self.ticks += u64::from(self.commands.runtime().frame_times().last_frame_ticks);
            input = held.clone();
        }
        Ok(())
    }

    /// Holds the input until `look` says that the step is over; `look` can add to the frame that comes next.
    fn hold_until(
        &mut self,
        held: &HeldInput,
        limit_sec: f64,
        mut look: impl FnMut(&mut Self, &mut Json) -> Result<bool>,
    ) -> Result<StepEnd> {
        let interval = self.ticks_for(LOOK_AGAIN_SEC);
        let end = self.ticks + self.ticks_for(limit_sec);
        loop {
            let mut frame = held.first_frame();
            if look(self, &mut frame)? {
                return Ok(StepEnd::Reached);
            }
            if self.ticks >= end {
                return Ok(StepEnd::TimeIsUp);
            }
            self.advance(interval.min(end - self.ticks), frame, &held.input)?;
            self.check_fail_if()?;
        }
    }

    fn evaluate(&mut self, check: &Check) -> Result<Found> {
        let answer = self.call(&check.tool, &check.params)?;
        let Some(actual) = check.find_actual(&answer) else {
            let message = format!("{check}: the path names nothing in the result");
            return Err(Error::new(ErrorCode::NotFound, message));
        };
        let is_met = check.is_met(&actual);
        Ok(Found { actual, is_met })
    }

    fn check_fail_if(&mut self) -> Result<()> {
        for (index, check) in self.scenario.fail_if.iter().enumerate() {
            let found = self.evaluate(check)?;
            if found.is_met {
                let actual = found.actual.to_compact_text();
                let message = format!("FailIf[{index}] is true ({check} is {actual})");
                return Err(refused(message));
            }
        }
        Ok(())
    }

    fn look_at(&mut self, target: &Target) -> Result<()> {
        let world = &self.commands.runtime().world;
        let point = find_position(world, target)?;
        let view = PlayerView::read(world)?;
        let look = view.look_along(point.offset_from(view.eye).as_vec3());
        self.advance(1, json_object! { "LookDelta": look }, &Json::object())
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
            let world = &run.commands.runtime().world;
            let point = find_position(world, target)?;
            let view = PlayerView::read(world)?;
            let toward = point.offset_from(view.feet).as_vec3();
            let toward = Vec3::new(toward.x, 0.0, toward.z);
            distance_m = toward.length();
            feet = view.feet;
            frame.set("LookDelta", view.turn_along(toward));
            Ok(distance_m <= within_m)
        })?;
        match end {
            StepEnd::Reached => Ok(()),
            StepEnd::TimeIsUp => Err(refused(format!(
                "did not get within {within_m} m in {max_sec} s: still {distance_m:.2} m away, at \
                 [{:.2}, {:.2}, {:.2}]",
                feet.x, feet.y, feet.z
            ))),
        }
    }

    fn wait_until(&mut self, check: &Check, held: &HeldInput, max_sec: f64) -> Result<()> {
        let mut actual = Json::Null;
        let end = self.hold_until(held, max_sec, |run, _| {
            let found = run.evaluate(check)?;
            actual = found.actual;
            Ok(found.is_met)
        })?;
        match end {
            StepEnd::Reached => Ok(()),
            StepEnd::TimeIsUp => {
                let actual = actual.to_compact_text();
                Err(refused(format!("{check} stayed {actual} for {max_sec} s")))
            }
        }
    }

    fn run_action(&mut self, action: &Action) -> Result<()> {
        match action {
            Action::Step { duration_sec, held } => {
                self.hold_until(held, *duration_sec, |_, _| Ok(false))?;
                Ok(())
            }
            Action::MoveTo {
                target,
                held,
                within_m,
                max_sec,
            } => self.move_to(target, held, *within_m, *max_sec),
            Action::LookAt(target) => self.look_at(target),
            Action::WaitUntil {
                check,
                held,
                max_sec,
            } => self.wait_until(check, held, *max_sec),
            Action::Check(check) => {
                let found = self.evaluate(check)?;
                if found.is_met {
                    return Ok(());
                }
                Err(refused(format!(
                    "{check} is {}, wanted {} {}",
                    found.actual.to_compact_text(),
                    check.compare.name(),
                    check.compare.value().to_compact_text()
                )))
            }
            Action::Call { tool, params } => self.call(tool, params).map(|_| ()),
        }
    }

    fn run_step(&mut self, index: usize, step: &Step) -> (Json, Result<()>) {
        let ticks_before = self.ticks;
        let done = self.run_action(&step.action);
        let done = done.and_then(|()| self.check_fail_if());
        let mut entry = json_object! {
            "Step": index,
            "Do": step.action.name(),
            "Ok": done.is_ok(),
            "SimSec": (self.ticks - ticks_before) as f64 * self.tick_sec,
        };
        if let Some(label) = &step.label {
            entry.set("Label", label.as_str());
        }
        if let Err(error) = &done {
            entry.set("Reason", error.message.as_str());
        }
        (entry, done)
    }

    /// The entry of the report, and whether the check holds.
    fn check_goal(&mut self, check: &Check) -> (Json, bool) {
        let found = self.evaluate(check);
        let is_met = found.as_ref().is_ok_and(|found| found.is_met);
        let mut entry = json_object! {
            "Tool": check.tool.as_str(), "Path": check.path.as_str(), "Ok": is_met,
        };
        entry.set(check.compare.name(), check.compare.value());
        match found {
            Ok(found) => entry.set("Actual", found.actual),
            Err(error) => {
                entry.set("Actual", Json::Null);
                entry.set("Reason", error.message);
            }
        }
        (entry, is_met)
    }

    fn play_once(&mut self, scene: Option<&str>) -> Played {
        self.frames = 0;
        self.ticks = 0;
        let start = Instant::now();
        let scenario = self.scenario;
        let mut failure = scene.and_then(|scene| {
            let loaded = self.call("scene_load", &json_object! { "Path": scene });
            let reason = loaded.err()?.message;
            Some(json_object! { "Step": 0, "Reason": reason })
        });
        let mut steps = Vec::new();
        for (index, step) in scenario.steps.iter().enumerate() {
            if failure.is_some() {
                break;
            }
            let (entry, done) = self.run_step(index, step);
            steps.push(entry);
            let reason = done.err().map(|error| error.message);
            failure = reason.map(|reason| json_object! { "Step": index, "Reason": reason });
        }
        let checked: Vec<_> = scenario
            .goal
            .iter()
            .map(|goal| self.check_goal(goal))
            .collect();
        if failure.is_none() && checked.iter().any(|(_, is_met)| !is_met) {
            let reason = "the steps ran but the goal was not reached";
            failure = Some(json_object! { "Reason": reason });
        }
        let goal: Vec<_> = checked.into_iter().map(|(entry, _)| entry).collect();
        let alive_entities = self.commands.runtime().world.entities().count();
        let mut report = json_object! {
            "Title": scenario.title.as_str(),
            "Passed": failure.is_none(),
            "Frames": self.frames,
            "SimSec": self.ticks as f64 * self.tick_sec,
            "WallSec": start.elapsed().as_secs_f64(),
            "AliveEntities": alive_entities,
            "Steps": steps,
            "Goal": goal,
        };
        if let Some(failure) = failure {
            report.set("Failure", failure);
        }
        if let Ok(performance) = self.call("perf_inspect", &Json::object()) {
            let frame_sec = self.commands.runtime().config().fixed_frame_sec();
            report.set(
                "FrameBudget",
                describe_frame_budget(&performance, frame_sec),
            );
            report.set("Performance", performance);
        }
        Played {
            report,
            frames: self.frames,
            ticks: self.ticks,
            alive_entities,
        }
    }

    /// Plays the scenario over and over in the same process, to see whether every run passes and leaves as many entities.
    fn soak(&mut self, scene: &str, runs: u32) -> Json {
        let start = Instant::now();
        let first = self.play_once(Some(scene));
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
            let mut summary = json_object! { "Run": summaries.len() + 1 };
            for key in [
                "Passed",
                "Frames",
                "SimSec",
                "WallSec",
                "AliveEntities",
                "Failure",
            ] {
                if let Some(value) = last.report.find(key) {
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
            last = self.play_once(Some(scene));
        }
        let alive_entities = last.alive_entities;
        let mut report = last.report;
        report.set("Passed", passed_runs == runs && is_stable);
        report.set("Frames", total_frames);
        report.set("SimSec", total_ticks as f64 * self.tick_sec);
        report.set("WallSec", start.elapsed().as_secs_f64());
        if !is_stable && !report.contains("Failure") {
            let reason = format!(
                "soak AliveEntities drifted from {baseline} after run 1 to {alive_entities}"
            );
            report.set("Failure", json_object! { "Reason": reason });
        }
        let soak = json_object! {
            "RunsRequested": runs,
            "RunsCompleted": summaries.len(),
            "RunsPassed": passed_runs,
            "EntityCountStable": is_stable,
            "BaselineAliveEntities": baseline,
            "FinalAliveEntities": alive_entities,
            "Runs": summaries,
        };
        report.set("Soak", soak);
        report
    }
}

/// The scene that every run after the first starts with.
fn scene_to_repeat(runtime: &Runtime, scenario: &Scenario) -> Result<String> {
    let scene = scenario.scene.as_deref().or(runtime.scene_path());
    scene.map(str::to_owned).ok_or_else(|| {
        refused(
            "playtest_run with Runs > 1 needs a loaded scene or a scenario 'Scene' to reload between \
             runs",
        )
    })
}

/// The report about the scenario, played `runs` times.
pub fn play(commands: &mut EditorCommands, scenario: &Scenario, runs: u32) -> Result<Json> {
    let mut run = Run {
        source: commands.source().clone(),
        tick_sec: commands.runtime().config().tick_sec(),
        commands,
        scenario,
        frames: 0,
        ticks: 0,
    };
    if runs <= 1 {
        return Ok(run.play_once(scenario.scene.as_deref()).report);
    }
    let scene = scene_to_repeat(run.commands.runtime(), scenario)?;
    Ok(run.soak(&scene, runs))
}
