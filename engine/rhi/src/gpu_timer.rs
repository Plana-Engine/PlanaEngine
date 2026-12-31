//! Measures how long the graphics card works on each pass.

use std::collections::VecDeque;
use std::sync::atomic::{AtomicU8, Ordering};
use std::sync::{Arc, Mutex, PoisonError};

use plana_core::measuring::Measuring;
use wgpu::Features;

use crate::Gpu;

#[derive(Clone, Debug, PartialEq)]
pub struct PassTime {
    pub pass: &'static str,
    pub ms: f64,
}

/// Of the newest frame that the graphics card has finished, which is a few frames old.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct GpuTimes {
    pub frame_ms: f64,
    /// Between the frame before and this one. Drawing the window of the tools and showing the picture count too.
    pub idle_ms: f64,
    /// In the order they ran.
    pub passes: Vec<PassTime>,
}

const MOST_LAPS: u32 = 127;
const BYTES: u64 = (MOST_LAPS as u64 + 1) * wgpu::QUERY_SIZE as u64;

/// The state of a buffer that is being mapped.
const WAITING: u8 = 0;
const READY: u8 = 1;
const FAILED: u8 = 2;

struct MeasuredFrame {
    readback: wgpu::Buffer,
    passes: Vec<&'static str>,
    state: Arc<AtomicU8>,
}

struct Queries {
    set: wgpu::QuerySet,
    resolved: wgpu::Buffer,
    ns_per_tick: f64,
}

/// Each lap is the time since the one before it. Measures nothing on graphics cards without timestamps, and only frames
/// that begin while there is a `Measuring`.
pub struct GpuTimer {
    queries: Option<Queries>,
    /// Whether this frame is measured.
    is_on: bool,
    passes: Vec<&'static str>,
    unread: VecDeque<MeasuredFrame>,
    free: Vec<wgpu::Buffer>,
    latest: GpuTimes,
    /// When the frame before it ended.
    last_end_tick: Option<u64>,
}

impl GpuTimer {
    pub fn new(gpu: &Gpu) -> Self {
        let needed = Features::TIMESTAMP_QUERY | Features::TIMESTAMP_QUERY_INSIDE_ENCODERS;
        let queries = gpu.device.features().contains(needed).then(|| Queries {
            set: gpu.device.create_query_set(&wgpu::QuerySetDescriptor {
                label: Some("pass times"),
                ty: wgpu::QueryType::Timestamp,
                count: MOST_LAPS + 1,
            }),
            resolved: gpu.device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("pass times"),
                size: BYTES,
                usage: wgpu::BufferUsages::QUERY_RESOLVE | wgpu::BufferUsages::COPY_SRC,
                mapped_at_creation: false,
            }),
            ns_per_tick: f64::from(gpu.queue.get_timestamp_period()),
        });
        Self {
            queries,
            is_on: false,
            passes: Vec::new(),
            unread: VecDeque::new(),
            free: Vec::new(),
            latest: GpuTimes::default(),
            last_end_tick: None,
        }
    }

    fn queries_of_frame(&self) -> Option<&Queries> {
        self.queries.as_ref().filter(|_| self.is_on)
    }

    pub fn start(&mut self, encoder: &mut wgpu::CommandEncoder) {
        self.read_finished();
        self.passes.clear();
        self.is_on = Measuring::is_on();
        if !self.is_on {
            self.latest = GpuTimes::default();
            self.last_end_tick = None;
        }
        if let Some(queries) = self.queries_of_frame() {
            encoder.write_timestamp(&queries.set, 0);
        }
    }

    /// What was recorded since the last lap was this pass.
    pub fn lap(&mut self, encoder: &mut wgpu::CommandEncoder, pass: &'static str) {
        let place = self.passes.len() as u32 + 1;
        if let Some(queries) = self.queries_of_frame().filter(|_| place <= MOST_LAPS) {
            encoder.write_timestamp(&queries.set, place);
            self.passes.push(pass);
        }
    }

    /// Records the last commands of the frame. Hand them over and then call `submitted`.
    pub fn finish(&mut self, gpu: &Gpu, encoder: &mut wgpu::CommandEncoder) {
        let Some(queries) = self.queries.as_ref().filter(|_| self.is_on) else {
            return;
        };
        let count = self.passes.len() as u32 + 1;
        encoder.resolve_query_set(&queries.set, 0..count, &queries.resolved, 0);
        let readback = self.free.pop().unwrap_or_else(|| {
            gpu.device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("pass times read back"),
                size: BYTES,
                usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
                mapped_at_creation: false,
            })
        });
        encoder.copy_buffer_to_buffer(&queries.resolved, 0, &readback, 0, BYTES);
        self.unread.push_back(MeasuredFrame {
            readback,
            passes: std::mem::take(&mut self.passes),
            state: Arc::new(AtomicU8::new(WAITING)),
        });
    }

    pub fn submitted(&self) {
        let Some(frame) = self.unread.back().filter(|_| self.is_on) else {
            return;
        };
        let state = Arc::clone(&frame.state);
        frame
            .readback
            .map_async(wgpu::MapMode::Read, .., move |mapped| {
                let new = if mapped.is_ok() { READY } else { FAILED };
                state.store(new, Ordering::Release);
            });
    }

    fn read_finished(&mut self) {
        while let Some(frame) = self.unread.pop_front() {
            match frame.state.load(Ordering::Acquire) {
                WAITING => {
                    self.unread.push_front(frame);
                    return;
                }
                READY => {
                    if let Ok(view) = frame.readback.get_mapped_range(..) {
                        let ticks: Vec<u64> = bytemuck::pod_collect_to_vec(&view);
                        let ns_per_tick = self.queries.as_ref().map_or(1.0, |q| q.ns_per_tick);
                        self.latest = times_of(&frame.passes, &ticks, ns_per_tick);
                        let last_end = self.last_end_tick.replace(ticks[frame.passes.len()]);
                        self.latest.idle_ms =
                            last_end.map_or(0.0, |end| ms_between(end, ticks[0], ns_per_tick));
                    }
                    frame.readback.unmap();
                    self.free.push(frame.readback);
                }
                _ => {}
            }
        }
    }

    /// Of the last frame, once the graphics card has finished it.
    pub fn read_latest(&mut self) -> &GpuTimes {
        self.read_finished();
        &self.latest
    }

    pub fn latest(&self) -> &GpuTimes {
        &self.latest
    }
}

fn ms_between(from: u64, to: u64, ns_per_tick: f64) -> f64 {
    to.saturating_sub(from) as f64 * ns_per_tick * 1e-6
}

/// Passes of the same name, such as one for each part of a frame, become one.
fn times_of(passes: &[&'static str], ticks: &[u64], ns_per_tick: f64) -> GpuTimes {
    let ms = |from, to| ms_between(from, to, ns_per_tick);
    let mut times: Vec<PassTime> = Vec::with_capacity(passes.len());
    for (&pass, span) in passes.iter().zip(ticks.windows(2)) {
        let ms = ms(span[0], span[1]);
        match times.iter_mut().find(|time| time.pass == pass) {
            Some(time) => time.ms += ms,
            None => times.push(PassTime { pass, ms }),
        }
    }
    GpuTimes {
        frame_ms: ms(ticks[0], ticks[passes.len()]),
        idle_ms: 0.0,
        passes: times,
    }
}

/// The submissions that the graphics card may still work on.
#[derive(Default)]
pub(crate) struct FramesInFlight(Mutex<VecDeque<wgpu::SubmissionIndex>>);

impl FramesInFlight {
    /// The frame to wait for before the next one may begin.
    pub fn add(&self, frame: wgpu::SubmissionIndex, most: usize) -> Option<wgpu::SubmissionIndex> {
        let mut frames = self.0.lock().unwrap_or_else(PoisonError::into_inner);
        frames.push_back(frame);
        (frames.len() >= most).then(|| frames.pop_front()).flatten()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn passes_of_the_same_name_are_added_up() {
        let times = times_of(&["sky", "blur", "sky"], &[100, 300, 400, 500, 9], 1e6);
        let time = |pass, ms| PassTime { pass, ms };
        assert_eq!(times.passes, [time("sky", 300.0), time("blur", 100.0)]);
        assert_eq!(times.frame_ms, 400.0);
    }
}
