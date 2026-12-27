use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::process::process_memory_bytes;
use plana_world::scheduler::Timing;
use plana_world::system::System;

use super::Runtime;
use crate::frame_times::{FrameTimes, describe_systems, list_systems};

const BYTES_PER_MEGABYTE: f64 = 1024.0 * 1024.0;

impl Runtime {
    pub fn frame_times(&self) -> &FrameTimes {
        &self.times
    }

    /// The systems that took the most time in all, the slowest first.
    pub fn slowest_systems(&self, most: usize) -> Vec<(&System, &Timing)> {
        list_systems(&self.systems, Some(most))
    }

    /// Forgets the slowest moments, such as those of loading, and the newest frames.
    pub fn reset_performance_peaks(&mut self) {
        self.times.reset_peaks();
        self.systems.reset_timing_peaks();
    }

    /// Lists the systems that took the most time, or every one with `None`.
    pub fn performance_snapshot(&self, most_systems: Option<usize>) -> Json {
        let tick_sec = self.config.tick_sec();
        let mut frames = self.times.describe_frames(tick_sec);
        frames.set("WarmupFrames", self.config.timing_warmup_frames);
        let mut ticks = self.times.describe_ticks();
        ticks.set("MaxTicksPerFrame", self.config.max_ticks_per_frame);
        ticks.set("TickBudgetMs", tick_sec * 1000.0);
        ticks.set("DroppedSimTimeSec", self.stats.dropped_sec);
        ticks.set(
            "FramesWithDroppedSimTime",
            self.stats.frames_with_dropped_time,
        );
        let mut memory = Json::object();
        if let Some(bytes) = process_memory_bytes() {
            memory.set("ProcessMb", bytes as f64 / BYTES_PER_MEGABYTE);
        }
        json_object! {
            "FramesExecuted": self.stats.frames,
            "SimTicksExecuted": self.simulation.tick,
            "FrameWallTimeMs": frames,
            "SlowestRecentFrame": self.times.describe_slowest_frame(),
            "Ticks": ticks,
            "CpuStagesMs": self.times.describe_stages(),
            "SystemsMs": describe_systems(&self.systems, most_systems),
            "Assets": json_object! { "PendingAsyncLoads": self.assets.loading_count() },
            "World": json_object! {
                "AliveEntities": self.world.entities().count(),
                "HotReloadEvents": self.stats.files_reloaded,
            },
            "Memory": memory,
        }
    }
}
