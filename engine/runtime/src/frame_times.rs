//! How long the frames take on the CPU, and what made the slow ones slow.

use std::collections::VecDeque;

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::NamedEnum;
use plana_world::scheduler::{Scheduler, Timing};
use plana_world::system::{System, SystemStage};

const STAGE_COUNT: usize = SystemStage::ALL.len();
const SLOWEST_SYSTEM_COUNT: usize = 5;

pub(crate) type StageTimes = [f64; STAGE_COUNT];

/// The times of something that happens again and again.
#[derive(Clone, Copy, Debug, Default)]
pub struct Durations {
    pub count: u64,
    pub last_ms: f64,
    pub total_ms: f64,
    pub max_ms: f64,
}

impl Durations {
    pub fn add(&mut self, ms: f64) {
        self.count += 1;
        self.last_ms = ms;
        self.total_ms += ms;
        self.max_ms = self.max_ms.max(ms);
    }

    pub fn average_ms(&self) -> f64 {
        self.total_ms / self.count.max(1) as f64
    }

    fn reset_peak(&mut self) {
        self.max_ms = self.last_ms;
    }

    fn describe(&self) -> Json {
        json_object! {
            "LastMs": self.last_ms,
            "AvgMs": self.average_ms(),
            "MaxMs": self.max_ms,
        }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct SystemTime {
    pub name: String,
    pub ms: f64,
}

#[derive(Clone, Debug, Default)]
pub struct FrameSample {
    /// The first frame is 1.
    pub frame: u64,
    pub ms: f64,
    pub ticks: u32,
    pub stage_ms: StageTimes,
    /// The slowest first; those that took no time are left out.
    pub slowest_systems: Vec<SystemTime>,
}

/// The newest frames.
#[derive(Clone, Debug, Default)]
pub struct FrameHistory {
    samples: VecDeque<FrameSample>,
}

impl FrameHistory {
    pub const CAPACITY: usize = 600;

    pub fn add(&mut self, sample: FrameSample) {
        if self.samples.len() == Self::CAPACITY {
            self.samples.pop_front();
        }
        self.samples.push_back(sample);
    }

    /// The oldest first.
    pub fn samples(&self) -> &VecDeque<FrameSample> {
        &self.samples
    }

    /// The first of equally slow ones.
    pub fn slowest(&self) -> Option<&FrameSample> {
        self.samples
            .iter()
            .rev()
            .max_by(|a, b| a.ms.total_cmp(&b.ms))
    }

    /// `fraction` of the frames took at most this long.
    pub fn percentile_ms(&self, fraction: f64) -> f64 {
        let mut times: Vec<f64> = self.samples.iter().map(|sample| sample.ms).collect();
        if times.is_empty() {
            return 0.0;
        }
        let rank = (fraction * times.len() as f64).ceil() as usize;
        let nth = rank.clamp(1, times.len()) - 1;
        *times.select_nth_unstable_by(nth, f64::total_cmp).1
    }
}

/// The CPU times since the start, or since `reset_peaks`.
#[derive(Clone, Debug, Default)]
pub struct FrameTimes {
    pub frames: Durations,
    /// Longer than 1.5 ticks.
    pub long_frames: u64,
    pub ticks: Durations,
    pub last_frame_ticks: u32,
    pub max_frame_ticks: u32,
    /// Per frame, all of its ticks together.
    stages: [Durations; STAGE_COUNT],
    pub history: FrameHistory,
    this_frame: ThisFrame,
}

#[derive(Clone, Debug, Default)]
struct ThisFrame {
    stage_ms: StageTimes,
    ticks_ms: Vec<f64>,
}

impl FrameTimes {
    pub fn stage(&self, stage: SystemStage) -> &Durations {
        &self.stages[stage as usize]
    }

    pub(crate) fn begin_frame(&mut self) {
        self.this_frame.stage_ms = StageTimes::default();
        self.this_frame.ticks_ms.clear();
    }

    pub(crate) fn add_stage(&mut self, stage: SystemStage, ms: f64) {
        self.this_frame.stage_ms[stage as usize] += ms;
    }

    pub(crate) fn add_tick(&mut self, ms: f64) {
        self.this_frame.ticks_ms.push(ms);
    }

    pub(crate) fn end_frame(&mut self, frame: u64, ms: f64, tick_sec: f64, systems: &Scheduler) {
        self.frames.add(ms);
        self.long_frames += u64::from(ms > long_frame_ms(tick_sec));
        for (stage, &stage_ms) in self.stages.iter_mut().zip(&self.this_frame.stage_ms) {
            stage.add(stage_ms);
        }
        for &tick_ms in &self.this_frame.ticks_ms {
            self.ticks.add(tick_ms);
        }
        self.last_frame_ticks = self.this_frame.ticks_ms.len() as u32;
        self.max_frame_ticks = self.max_frame_ticks.max(self.last_frame_ticks);
        self.history.add(FrameSample {
            frame,
            ms,
            ticks: self.last_frame_ticks,
            stage_ms: self.this_frame.stage_ms,
            slowest_systems: find_slowest_systems(systems),
        });
    }

    pub(crate) fn reset_peaks(&mut self) {
        self.frames.reset_peak();
        self.ticks.reset_peak();
        self.stages.iter_mut().for_each(Durations::reset_peak);
        self.max_frame_ticks = self.last_frame_ticks;
        self.history = FrameHistory::default();
    }

    pub(crate) fn describe_frames(&self, tick_sec: f64) -> Json {
        let mut frames = self.frames.describe();
        frames.set("TotalMs", self.frames.total_ms);
        frames.set("TimedFrames", self.frames.count);
        frames.set("LongFrames", self.long_frames);
        frames.set("LongFrameThresholdMs", long_frame_ms(tick_sec));
        frames.set("RecentFrames", self.history.samples.len());
        for (key, fraction) in [
            ("RecentP50Ms", 0.50),
            ("RecentP95Ms", 0.95),
            ("RecentP99Ms", 0.99),
        ] {
            frames.set(key, self.history.percentile_ms(fraction));
        }
        frames
    }

    pub(crate) fn describe_ticks(&self) -> Json {
        let mut ticks = self.ticks.describe();
        ticks.set("LastFrameTicks", self.last_frame_ticks);
        ticks.set("MaxFrameTicks", self.max_frame_ticks);
        ticks.set("TimedTicks", self.ticks.count);
        ticks
    }

    pub(crate) fn describe_stages(&self) -> Json {
        let mut stages = Json::object();
        for (&(name, _), times) in SystemStage::ALL.iter().zip(&self.stages) {
            stages.set(name, times.describe());
        }
        stages
    }

    /// Null while no frame is kept.
    pub(crate) fn describe_slowest_frame(&self) -> Json {
        let Some(slowest) = self.history.slowest() else {
            return Json::Null;
        };
        let mut stages = Json::object();
        for (&(name, _), &ms) in SystemStage::ALL.iter().zip(&slowest.stage_ms) {
            stages.set(name, ms);
        }
        let describe = |system: &SystemTime| json_object! { "Name": &system.name, "Ms": system.ms };
        json_object! {
            "Frame": slowest.frame,
            "WallMs": slowest.ms,
            "Ticks": slowest.ticks,
            "StagesMs": stages,
            "SlowestSystems": Json::Array(slowest.slowest_systems.iter().map(describe).collect()),
        }
    }
}

/// A frame that takes longer than this is seen as a stutter.
pub fn long_frame_ms(tick_sec: f64) -> f64 {
    tick_sec * 1500.0
}

fn find_slowest_systems(systems: &Scheduler) -> Vec<SystemTime> {
    let mut slowest: Vec<(&str, f64)> = Vec::with_capacity(SLOWEST_SYSTEM_COUNT + 1);
    for (system, timing) in systems
        .timings()
        .filter(|(_, timing)| timing.frame_ms > 0.0)
    {
        let place = slowest.partition_point(|&(_, ms)| ms >= timing.frame_ms);
        if place < SLOWEST_SYSTEM_COUNT {
            slowest.insert(place, (system.name(), timing.frame_ms));
            slowest.truncate(SLOWEST_SYSTEM_COUNT);
        }
    }
    let name = |(name, ms): (&str, f64)| SystemTime {
        name: name.to_owned(),
        ms,
    };
    slowest.into_iter().map(name).collect()
}

/// Those that took the most time in all come first; `None` gives all of them.
pub(crate) fn list_systems(systems: &Scheduler, most: Option<usize>) -> Vec<(&System, &Timing)> {
    let mut ran: Vec<_> = systems
        .timings()
        .filter(|(_, timing)| timing.run_count > 0)
        .collect();
    ran.sort_by(|(_, a), (_, b)| b.total_ms.total_cmp(&a.total_ms));
    ran.truncate(most.unwrap_or(usize::MAX));
    ran
}

pub(crate) fn describe_systems(systems: &Scheduler, most: Option<usize>) -> Json {
    let describe = |(system, timing): (&System, &Timing)| {
        json_object! {
            "Name": system.name(),
            "Stage": system.stage().name(),
            "Runs": timing.run_count,
            "TotalMs": timing.total_ms,
            "AvgMs": timing.total_ms / timing.run_count as f64,
            "MaxMs": timing.max_ms,
        }
    };
    let listed = list_systems(systems, most);
    Json::Array(listed.into_iter().map(describe).collect())
}
