//! How long frames, ticks, stages and systems take.

use std::cmp::Reverse;
use std::collections::VecDeque;
use std::sync::Arc;
use std::time::{Duration, Instant};

use plana_core::heap_use::{self, HeapReport, HeapUser};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::measuring::Measuring;
use plana_core::reflect::NamedEnum;
use plana_core::sections::{self, SectionTime};
use plana_core::workers;
use plana_net::traffic::SentTraffic;
use plana_platform::process::process_memory_bytes;
use plana_rhi::{Gpu, GpuMemory};
use plana_world::debug_draw::DebugDraw;
use plana_world::scheduler::Timing;
use plana_world::system::{System, SystemStage};

use super::Runtime;
use crate::level_file::ParkedUnit;
use crate::sounds::Audio;

const DETAILS_BEGIN: &str = "stages, systems, sections, worker threads and GPU passes are measured only from now on, \
                             until ten minutes after the last question: let some frames run and ask again";

const HEAP_BEGINS: &str = "who holds the process memory is being read: ask again in some seconds";

const STAGES: usize = SystemStage::ALL.len();
/// A frame that takes longer than this many ticks is a visible stutter.
const LONG_FRAME_TICKS: f64 = 1.5;
/// How long the details are measured after somebody asked for them.
const MEASURED_FOR: Duration = Duration::from_mins(10);

/// The measured times of one thing that happens again and again.
#[derive(Clone, Copy, Debug, Default)]
pub struct RepeatedTime {
    pub count: u64,
    pub last_ms: f64,
    pub total_ms: f64,
    pub max_ms: f64,
}

impl RepeatedTime {
    fn add(&mut self, ms: f64) {
        self.count += 1;
        self.last_ms = ms;
        self.total_ms += ms;
        self.max_ms = self.max_ms.max(ms);
    }
    pub fn average_ms(&self) -> f64 {
        self.total_ms / self.count.max(1) as f64
    }
}

/// The recent frames are all of the same kind: with their stages, systems and sections, or without.
#[derive(Clone, Debug)]
pub struct TimedFrame {
    /// Counts from 1.
    pub number: u64,
    pub wall_ms: f64,
    pub ticks: u32,
    stage_ms: [f64; STAGES],
    /// Slowest first.
    pub slowest_systems: [Option<(Arc<str>, f64)>; TimedFrame::SLOWEST_SYSTEMS],
    /// Those that took at least `LEAST_SECTION_MS`. What ran in one follows it, the slowest first.
    pub sections: Vec<SectionTime>,
}

impl TimedFrame {
    pub const SLOWEST_SYSTEMS: usize = 5;
    const LEAST_SECTION_MS: f64 = 0.1;

    pub fn stage_ms(&self, stage: SystemStage) -> f64 {
        self.stage_ms[stage as usize]
    }

    fn note_system(&mut self, name: &Arc<str>, ms: f64) {
        let is_slower = |slot: &Option<(Arc<str>, f64)>| {
            ms > slot.as_ref().map_or(0.0, |(_, slower_ms)| *slower_ms)
        };
        if let Some(place) = self.slowest_systems.iter().position(is_slower) {
            self.slowest_systems[place..].rotate_right(1);
            self.slowest_systems[place] = Some((name.clone(), ms));
        }
    }

    fn inspect(&self, has_details: bool) -> Json {
        let mut told = json_object! {
            "frame": self.number,
            "wall_ms": self.wall_ms,
            "ticks": self.ticks,
        };
        if !has_details {
            return told;
        }
        let mut stages = Json::object();
        for (&(name, _), ms) in SystemStage::ALL.iter().zip(self.stage_ms) {
            stages.set(name, ms);
        }
        let systems = self.slowest_systems.iter().flatten();
        let systems = systems.map(|(name, ms)| json_object! { "name": &**name, "ms": *ms });
        let sections = self.sections.iter().map(inspect_section);
        told.set("stages_ms", stages);
        told.set("slowest_systems", systems.collect::<Vec<_>>());
        told.set("sections", sections.collect::<Vec<_>>());
        told
    }
}

fn inspect_section(section: &SectionTime) -> Json {
    let mut told = json_object! {
        "name": section.name, "ms": section.ms, "ran_ms": section.ran_ms, "runs": section.runs,
    };
    if let Some(within) = section.within {
        told.set("within", within);
    }
    if let Some(work) = section.waited_for {
        told.set("waited_for", work);
    }
    told
}

/// Of the last frames.
fn inspect_workers() -> Json {
    let pools = workers::loads().into_iter().map(|load| {
        json_object! {
            "pool": load.pool,
            "threads": load.threads,
            "busy_percent": (load.busy * 10_000.0).round() / 100.0,
            "waiting_jobs": load.waiting,
        }
    });
    pools.collect::<Vec<_>>().into()
}

/// A section over all frames.
#[derive(Clone, Copy)]
struct SectionTotal {
    name: &'static str,
    within: Option<&'static str>,
    /// Of the frames that it ran in.
    time: RepeatedTime,
    /// How long of it the thread ran on a processor, or all of it where that is not known.
    ran_ms: f64,
}

/// The frame that runs now.
#[derive(Clone)]
struct RunningFrame {
    has_details: bool,
    start: Instant,
    last_lap: Instant,
    stage_ms: [f64; STAGES],
    /// Of the thread that draws.
    sections: Vec<SectionTime>,
}

impl RunningFrame {
    fn start(has_details: bool) -> Self {
        let now = Instant::now();
        Self {
            has_details,
            start: now,
            last_lap: now,
            stage_ms: [0.0; STAGES],
            sections: Vec::new(),
        }
    }
}

#[derive(Clone)]
pub struct FrameTimes {
    running: RunningFrame,
    pub frames: RepeatedTime,
    pub ticks: RepeatedTime,
    stages: [RepeatedTime; STAGES],
    sections: Vec<SectionTotal>,
    pub long_frames: u64,
    pub max_frame_ticks: u32,
    recent: VecDeque<TimedFrame>,
}

impl Default for FrameTimes {
    fn default() -> Self {
        Self {
            running: RunningFrame::start(false),
            frames: RepeatedTime::default(),
            ticks: RepeatedTime::default(),
            stages: [RepeatedTime::default(); STAGES],
            sections: Vec::new(),
            long_frames: 0,
            max_frame_ticks: 0,
            recent: VecDeque::with_capacity(Self::RECENT_FRAMES),
        }
    }
}

impl FrameTimes {
    pub const RECENT_FRAMES: usize = 600;

    pub(super) fn starting_threads() -> Self {
        workers::start_frame_threads();
        Self::default()
    }

    pub(super) fn start_frame(&mut self, has_details: bool) {
        self.running = RunningFrame::start(has_details);
        if has_details {
            // Those between the frames, or of a frame that was not counted.
            sections::take();
        }
    }

    /// The frames until now have other details than those that come.
    fn forget_recent(&mut self) {
        self.recent.clear();
        workers::forget_load(false);
    }

    /// Counts the time since the last lap to `stage`.
    pub(super) fn lap(&mut self, stage: SystemStage) {
        if !self.running.has_details {
            return;
        }
        let now = Instant::now();
        let lap = now.duration_since(self.running.last_lap);
        self.running.stage_ms[stage as usize] += lap.as_secs_f64() * 1000.0;
        self.running.last_lap = now;
    }

    /// What another thread did for this frame.
    pub(super) fn add_sections(&mut self, sections: Vec<SectionTime>) {
        self.running.sections.extend(sections);
    }

    pub(super) fn note_tick(&mut self, start: Instant) {
        self.ticks.add(ms_since(start));
    }

    pub(super) fn end_frame<'a>(
        &mut self,
        number: u64,
        ticks: u32,
        long_frame_ms: f64,
        systems: impl Iterator<Item = (&'a System, &'a Timing)>,
    ) {
        let mut frame = TimedFrame {
            number,
            wall_ms: ms_since(self.running.start),
            ticks,
            stage_ms: self.running.stage_ms,
            slowest_systems: [const { None }; TimedFrame::SLOWEST_SYSTEMS],
            sections: Vec::new(),
        };
        if self.running.has_details {
            frame.sections = sections::take();
            frame.sections.append(&mut self.running.sections);
            for (system, timing) in systems {
                frame.note_system(system.shared_name(), timing.frame_ms);
            }
        }
        self.add(frame, long_frame_ms);
    }

    fn add(&mut self, mut frame: TimedFrame, long_frame_ms: f64) {
        self.frames.add(frame.wall_ms);
        self.long_frames += u64::from(frame.wall_ms > long_frame_ms);
        self.max_frame_ticks = self.max_frame_ticks.max(frame.ticks);
        if self.running.has_details {
            for (stage, ms) in self.stages.iter_mut().zip(frame.stage_ms) {
                stage.add(ms);
            }
        }
        for section in &frame.sections {
            self.add_section(section);
        }
        frame
            .sections
            .retain(|section| section.ms >= TimedFrame::LEAST_SECTION_MS);
        if self.recent.len() == Self::RECENT_FRAMES {
            self.recent.pop_front();
        }
        let frames_per_load = Self::RECENT_FRAMES as u64 / 2;
        if self.running.has_details && self.frames.count.is_multiple_of(frames_per_load) {
            workers::forget_load(true);
        }
        self.recent.push_back(frame);
    }

    fn add_section(&mut self, section: &SectionTime) {
        let &SectionTime { name, within, .. } = section;
        let is_it = |known: &SectionTotal| (known.name, known.within) == (name, within);
        let place = self.sections.iter().position(is_it);
        let place = place.unwrap_or_else(|| {
            self.sections.push(SectionTotal {
                name,
                within,
                time: RepeatedTime::default(),
                ran_ms: 0.0,
            });
            self.sections.len() - 1
        });
        self.sections[place].time.add(section.ms);
        self.sections[place].ran_ms += section.ran_ms.unwrap_or(section.ms);
    }

    /// Oldest first.
    pub fn recent(&self) -> impl ExactSizeIterator<Item = &TimedFrame> {
        self.recent.iter()
    }
    /// The first of those that took equally long.
    pub fn slowest_recent(&self) -> Option<&TimedFrame> {
        self.recent
            .iter()
            .rev()
            .max_by(|left, right| left.wall_ms.total_cmp(&right.wall_ms))
    }
    /// The time that `fraction` of the recent frames did not take longer than.
    pub fn recent_percentile_ms(&self, fraction: f64) -> f64 {
        let mut times: Vec<f64> = self.recent.iter().map(|frame| frame.wall_ms).collect();
        if times.is_empty() {
            return 0.0;
        }
        let rank = (fraction.clamp(0.0, 1.0) * times.len() as f64).ceil() as usize;
        let place = rank.clamp(1, times.len()) - 1;
        *times.select_nth_unstable_by(place, f64::total_cmp).1
    }

    fn reset_peaks(&mut self) {
        let times = [&mut self.frames, &mut self.ticks];
        let sections = self.sections.iter_mut().map(|section| &mut section.time);
        for time in times.into_iter().chain(&mut self.stages).chain(sections) {
            time.max_ms = time.last_ms;
        }
        if let Some(last) = self.recent.back() {
            self.max_frame_ticks = last.ticks;
        }
        self.forget_recent();
    }
}

fn ms_since(start: Instant) -> f64 {
    start.elapsed().as_secs_f64() * 1000.0
}

pub fn megabytes(bytes: u64) -> f64 {
    bytes as f64 / f64::from(1 << 20)
}

/// With the `most` functions that hold the most, and those whose share grew the most.
fn inspect_heap(heap: &HeapReport, most: usize) -> Json {
    let tenths = |bytes: f64| (bytes / f64::from(1 << 20) * 10.0).round() / 10.0;
    let parts = heap.parts.iter().map(|part| {
        json_object! {
            "name": part.name.as_str(),
            "mb": tenths(part.bytes as f64),
            "grown_mb": tenths(part.grown_bytes as f64),
        }
    });
    let describe = |user: &HeapUser| {
        json_object! {
            "function": user.function.as_str(),
            "called_by": user.called_by.clone(),
            "mb": tenths(user.bytes as f64),
            "grown_mb": tenths(user.grown_bytes as f64),
        }
    };
    let largest = heap.users.iter().take(most).map(describe);
    let mut grown: Vec<_> = heap.users.iter().filter(|it| it.grown_bytes > 0).collect();
    grown.sort_by_key(|user| Reverse(user.grown_bytes));
    let grown = grown.into_iter().take(most).map(describe);
    json_object! {
        "measured_sec_ago": (heap.made_at.elapsed().as_secs_f64() * 10.0).round() / 10.0,
        "mb": tenths(heap.bytes as f64),
        "parts": parts.collect::<Vec<_>>(),
        "largest": largest.collect::<Vec<_>>(),
        "most_grown": grown.collect::<Vec<_>>(),
    }
}

impl Runtime {
    pub fn frame_times(&self) -> &FrameTimes {
        &self.times
    }
    pub fn long_frame_ms(&self) -> f64 {
        self.config.tick_sec() * 1000.0 * LONG_FRAME_TICKS
    }

    /// Those that ran while the details were measured, the one with the most total time first.
    pub fn systems_by_total_time(&self) -> Vec<(&System, &Timing)> {
        let mut systems: Vec<_> = self.systems.timings().collect();
        systems.retain(|(_, timing)| timing.timed_runs > 0);
        systems.sort_by(|(_, left), (_, right)| right.total_ms.total_cmp(&left.total_ms));
        systems
    }

    /// From the next frame on, all that `inspect_performance` tells is measured for some minutes. Without that only the
    /// time of whole frames and ticks is.
    pub fn ask_for_details(&self) {
        self.details_asked_at.set(Some(Instant::now()));
    }

    pub(super) fn measure_what_is_asked(&mut self) {
        let asked_at = self.details_asked_at.get();
        let is_asked = asked_at.is_some_and(|asked| asked.elapsed() < MEASURED_FOR);
        if is_asked != self.measuring.is_some() {
            self.measuring = is_asked.then(Measuring::start);
            self.times.forget_recent();
        }
    }

    /// Measures the maxima and the recent frames from now on, with all details.
    pub fn reset_time_peaks(&mut self) {
        self.ask_for_details();
        self.measure_what_is_asked();
        self.times.reset_peaks();
        self.systems.reset_timing_peaks();
        heap_use::reset_growth();
    }

    /// Where the time goes, with the `most` slowest systems and sections. Asks for the details too.
    pub fn inspect_performance(&self, most: usize) -> Json {
        self.ask_for_details();
        let has_details = self.measuring.is_some();
        let (times, stats) = (&self.times, &self.stats);
        let slowest = times.slowest_recent();
        let debug_lines = self.world.service::<DebugDraw>();
        let audio = self.world.service::<Audio>();
        let parked = self.divided_level().parked();
        let mut told = json_object! {
            "frames_executed": stats.frames,
            "sim_ticks_executed": self.simulation.tick,
            "frame_wall_time_ms": json_object! {
                "last_ms": times.frames.last_ms,
                "avg_ms": times.frames.average_ms(),
                "max_ms": times.frames.max_ms,
                "total_ms": times.frames.total_ms,
                "timed_frames": times.frames.count,
                "long_frames": times.long_frames,
                "long_frame_threshold_ms": self.long_frame_ms(),
                "recent_frames": times.recent().len(),
                "recent_p50_ms": times.recent_percentile_ms(0.50),
                "recent_p95_ms": times.recent_percentile_ms(0.95),
                "recent_p99_ms": times.recent_percentile_ms(0.99),
            },
            "slowest_recent_frame": slowest.map_or(Json::Null, |frame| frame.inspect(has_details)),
            "ticks": json_object! {
                "last_frame_ticks": stats.last_frame_ticks,
                "max_frame_ticks": times.max_frame_ticks,
                "max_ticks_per_frame": self.config.max_ticks_per_frame,
                "last_tick_ms": times.ticks.last_ms,
                "avg_tick_ms": times.ticks.average_ms(),
                "max_tick_ms": times.ticks.max_ms,
                "timed_ticks": times.ticks.count,
                "tick_budget_ms": self.config.tick_sec() * 1000.0,
                "dropped_sim_time_sec": stats.dropped_sec,
                "frames_with_dropped_sim_time": stats.frames_with_dropped_time,
            },
            "audio_output": audio.map_or(Json::Null, |audio| audio.engine.inspect_output()),
            "world": json_object! {
                "alive_entities": self.world.entities().count(),
                "parked_entities": self.world.entities().parked_count(),
                "parked_in_memory": parked.map(ParkedUnit::count_in_memory).sum::<usize>(),
                "debug_lines": debug_lines.map_or(0, |debug| debug.lines().len()),
                "hot_reload_events": stats.files_reloaded,
            },
            "memory": self.inspect_memory(most),
            "multiplayer_sent_last_second": self.sent_traffic().map(SentTraffic::describe),
        };
        if has_details {
            told.set("cpu_stages_ms", self.inspect_stage_times());
            told.set("systems_ms", self.inspect_system_times(most));
            told.set("sections_ms", self.inspect_section_times(most));
            told.set("worker_threads", inspect_workers());
            told.set("gpu", self.inspect_gpu_times());
        } else {
            told.set("missing", DETAILS_BEGIN);
        }
        told
    }

    /// `None` without a renderer.
    pub fn gpu_memory(&self) -> Option<GpuMemory> {
        self.gpu().and_then(Gpu::memory)
    }

    /// With the `most` largest meshes.
    fn inspect_memory(&self, most: usize) -> Json {
        let mut told = json_object! { "process_mb": process_memory_bytes().map(megabytes) };
        let heap = heap_use::ask_for_report().filter(|heap| heap.bytes > 0);
        if let Some(heap) = heap {
            told.set("heap", inspect_heap(&heap, most));
        } else {
            told.set("missing", HEAP_BEGINS);
        }
        if let Some(memory) = self.gpu_memory() {
            told.set("gpu_used_mb", megabytes(memory.used_bytes));
            told.set("gpu_reserved_mb", megabytes(memory.reserved_bytes));
            let parts = memory.parts.iter();
            let parts = parts.map(|part| {
                let mb = (megabytes(part.bytes) * 10.0).round() / 10.0;
                json_object! { "name": part.name.as_str(), "mb": mb }
            });
            told.set("gpu_parts", parts.collect::<Vec<_>>());
        }
        if let Some(renderer) = self.renderer() {
            let buffers = renderer.mesh_buffers();
            let buffers = buffers.iter().map(|buffer| {
                json_object! {
                    "name": buffer.name,
                    "used_mb": megabytes(buffer.used_bytes),
                    "gaps_mb": megabytes(buffer.gap_bytes),
                    "size_mb": megabytes(buffer.size_bytes),
                    "limit_mb": megabytes(buffer.limit_bytes),
                }
            });
            told.set("mesh_buffers", buffers.collect::<Vec<_>>());
            let meshes = renderer.largest_meshes(most);
            let meshes = meshes.iter().map(|mesh| {
                json_object! {
                    "path": mesh.path.text(),
                    "vertices": mesh.vertices,
                    "triangles": mesh.triangles,
                    "mb": megabytes(mesh.bytes),
                }
            });
            told.set("largest_meshes", meshes.collect::<Vec<_>>());
        }
        told
    }

    fn inspect_gpu_times(&self) -> Json {
        let Some(times) = self.gpu_times() else {
            return json_object! { "graphics_active": false };
        };
        let passes = times.passes.iter();
        json_object! {
            "graphics_active": true,
            "frame_time_ms": times.frame_ms,
            "idle_before_frame_ms": times.idle_ms,
            "passes": passes
                .map(|time| json_object! { "name": time.pass, "duration_ms": time.ms })
                .collect::<Vec<_>>(),
        }
    }

    fn inspect_stage_times(&self) -> Json {
        let mut stages = Json::object();
        for (&(name, _), time) in SystemStage::ALL.iter().zip(&self.times.stages) {
            let time = json_object! {
                "last_ms": time.last_ms, "avg_ms": time.average_ms(), "max_ms": time.max_ms,
            };
            stages.set(name, time);
        }
        stages
    }

    fn inspect_system_times(&self, most: usize) -> Json {
        let systems = self.systems_by_total_time().into_iter().take(most);
        let described = systems.map(|(system, timing)| {
            json_object! {
                "name": system.name(),
                "stage": system.stage().name(),
                "runs": timing.timed_runs,
                "total_ms": timing.total_ms,
                "avg_ms": timing.average_ms(),
                "max_ms": timing.max_ms,
            }
        });
        described.collect::<Vec<_>>().into()
    }

    /// Those with the most total time.
    fn inspect_section_times(&self, most: usize) -> Json {
        let mut sections = self.times.sections.clone();
        sections.sort_by(|left, right| right.time.total_ms.total_cmp(&left.time.total_ms));
        let described = sections.iter().take(most).map(|section| {
            let time = &section.time;
            let mut told = json_object! {
                "name": section.name,
                "frames": time.count,
                "total_ms": time.total_ms,
                "avg_ms": time.average_ms(),
                "avg_ran_ms": section.ran_ms / time.count.max(1) as f64,
                "max_ms": time.max_ms,
            };
            if let Some(within) = section.within {
                told.set("within", within);
            }
            told
        });
        described.collect::<Vec<_>>().into()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn frame(number: u64, wall_ms: f64) -> TimedFrame {
        TimedFrame {
            number,
            wall_ms,
            ticks: 1,
            stage_ms: [0.0; STAGES],
            slowest_systems: Default::default(),
            sections: Vec::new(),
        }
    }

    #[test]
    fn the_newest_frames_are_kept_with_their_slowest_and_percentiles() {
        let mut times = FrameTimes::default();
        assert!(times.slowest_recent().is_none());
        assert_eq!(times.recent_percentile_ms(0.99), 0.0);

        for number in 1..=100 {
            times.add(frame(number, number as f64), 90.0);
        }
        assert_eq!(times.long_frames, 10);
        for (fraction, ms) in [
            (0.0, 1.0),
            (0.5, 50.0),
            (0.95, 95.0),
            (0.99, 99.0),
            (1.0, 100.0),
        ] {
            assert_eq!(times.recent_percentile_ms(fraction), ms);
        }
        assert_eq!(times.slowest_recent().unwrap().number, 100);

        for number in 0..FrameTimes::RECENT_FRAMES as u64 {
            times.add(frame(101 + number, 1.0), 90.0);
        }
        assert_eq!(times.recent().len(), FrameTimes::RECENT_FRAMES);
        assert_eq!(times.recent().next().unwrap().number, 101);
        assert_eq!(times.slowest_recent().unwrap().number, 101);
        assert_eq!(times.recent_percentile_ms(0.99), 1.0);

        assert_eq!(times.frames.max_ms, 100.0);
        times.reset_peaks();
        assert_eq!(times.recent().len(), 0);
        assert_eq!(times.frames.max_ms, 1.0);
    }

    #[test]
    fn a_frame_keeps_its_slowest_systems_slowest_first() {
        let names = |frame: &TimedFrame| {
            let systems = frame.slowest_systems.iter().flatten();
            systems.map(|(name, _)| &**name).collect::<String>()
        };
        let mut full = frame(1, 0.0);
        for (name, ms) in ["a", "b", "c", "d", "e", "f", "g"]
            .into_iter()
            .zip([3.0, 1.0, 7.0, 0.0, 5.0, 2.0, 4.0])
        {
            full.note_system(&name.into(), ms);
        }
        assert_eq!(names(&full), "cegaf");

        let mut few = frame(1, 0.0);
        few.note_system(&"x".into(), 1.5);
        few.note_system(&"idle".into(), 0.0);
        assert_eq!(names(&few), "x");
    }
}
