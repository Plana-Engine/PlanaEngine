//! Which pass the graphics card is at, so that a lost device can say where the card stopped. Marks take time in every
//! frame, so there are only some on a machine whose card stopped not long ago.
//!
//! Marks are commands of wgpu among the others of the frame. The markers of drivers need a command buffer of their own,
//! and each one costs more the more buffers and textures there are.

use std::collections::VecDeque;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex, PoisonError};
use std::time::{Duration, SystemTime};

use plana_core::error::Result;
use plana_platform::disk::write_file_atomic;

use crate::Gpu;
use crate::vulkan::Mark;

/// The oldest is recorded anew, when the card has long been done with it.
const REMEMBERED_FRAMES: usize = 2 * Gpu::FRAMES_IN_FLIGHT;

/// How many passes that had begun before the last one are named.
const NAMED_BEFORE: usize = 3;

/// A file that is as old as the last stop of the graphics card.
pub(crate) struct StopRecord(PathBuf);

impl StopRecord {
    const REMEMBERED_FOR: Duration = Duration::from_hours(7 * 24);

    pub fn new(folder: &Path) -> Self {
        Self(folder.join("gpu_stopped"))
    }

    pub fn is_recent(&self) -> bool {
        let written = std::fs::metadata(&self.0).and_then(|file| file.modified());
        let age = written.map(|time| SystemTime::now().duration_since(time).unwrap_or_default());
        age.is_ok_and(|age| age < Self::REMEMBERED_FOR)
    }

    pub fn renew(&self) {
        if let Err(error) = write_file_atomic(&self.0, &[]) {
            log::warn!(
                "The next stop of the graphics card will not tell its pass: {}",
                error.message
            );
        }
    }
}

#[derive(Default)]
struct MarkedFrame {
    passes: Vec<&'static str>,
    /// One for each pass, and maybe more from an earlier frame.
    marks: Vec<Mark>,
}

pub(crate) struct PassMarks {
    /// Those that were handed over, the newest last.
    frames: Mutex<VecDeque<MarkedFrame>>,
}

impl PassMarks {
    /// `None` where marks cannot be read.
    pub fn new(device: &wgpu::Device) -> Result<Option<Self>> {
        let is_possible = Mark::new(device)?.is_some();
        Ok(is_possible.then(|| Self {
            frames: Mutex::default(),
        }))
    }

    fn next_frame(&self) -> MarkedFrame {
        let mut frames = self.frames.lock().unwrap_or_else(PoisonError::into_inner);
        let is_full = frames.len() >= REMEMBERED_FRAMES;
        let mut frame = is_full
            .then(|| frames.pop_front())
            .flatten()
            .unwrap_or_default();
        frame.passes.clear();
        frame
    }

    pub fn describe(&self) -> String {
        let frames = self.frames.lock().unwrap_or_else(PoisonError::into_inner);
        let stopped = frames.iter().find_map(|frame| {
            let mut marks = frame.marks.iter().take(frame.passes.len());
            let begun = marks.position(|mark| !mark.is_cleared())?;
            Some(describe_place(&frame.passes, begun))
        });
        stopped
            .unwrap_or_else(|| "The graphics card had come to the end of its last frame".to_owned())
    }
}

/// A card works on several passes at once, so those before the one it had come to may not have been done either.
fn describe_place(passes: &[&'static str], begun: usize) -> String {
    let place = format!("The graphics card had come to the pass '{}'", passes[begun]);
    let earlier: Vec<_> = passes[..begun]
        .iter()
        .rev()
        .take(NAMED_BEFORE)
        .map(|pass| format!("'{pass}'"))
        .collect();
    if earlier.is_empty() {
        return format!("{place}, the first of its frame");
    }
    let earlier = earlier.join(", ");
    format!("{place}. It stopped in it or in one shortly before: {earlier}")
}

/// Records the commands of a frame, pass after pass.
pub struct FrameEncoder {
    device: wgpu::Device,
    encoder: wgpu::CommandEncoder,
    /// Run before those of the encoder.
    recorded: Vec<wgpu::CommandBuffer>,
    marked: Option<(Arc<PassMarks>, MarkedFrame)>,
}

impl FrameEncoder {
    pub(crate) fn new(device: &wgpu::Device, marks: Option<Arc<PassMarks>>) -> Self {
        Self {
            encoder: device.create_command_encoder(&wgpu::CommandEncoderDescriptor::default()),
            device: device.clone(),
            recorded: Vec::new(),
            marked: marks.map(|marks| {
                let frame = marks.next_frame();
                (marks, frame)
            }),
        }
    }

    /// What was recorded since the last pass was this one.
    pub(crate) fn end_pass(&mut self, pass: &'static str) {
        let Some((_, frame)) = &mut self.marked else {
            return;
        };
        let place = frame.passes.len();
        if place == frame.marks.len() {
            let Ok(Some(mark)) = Mark::new(&self.device) else {
                return;
            };
            frame.marks.push(mark);
        }
        let mark = &frame.marks[place];
        mark.set();
        frame.passes.push(pass);
        self.encoder
            .clear_buffer(&mark.buffer, 0, Some(Mark::BYTES));
    }

    /// After what was recorded until now.
    pub fn run_next(&mut self, commands: wgpu::CommandBuffer) {
        let description = wgpu::CommandEncoderDescriptor::default();
        let next = self.device.create_command_encoder(&description);
        let before = std::mem::replace(&mut self.encoder, next);
        self.recorded.extend([before.finish(), commands]);
    }

    /// To be handed over now.
    pub fn finish(mut self) -> Vec<wgpu::CommandBuffer> {
        self.recorded.push(self.encoder.finish());
        if let Some((marks, frame)) = self.marked {
            let mut frames = marks.frames.lock().unwrap_or_else(PoisonError::into_inner);
            frames.push_back(frame);
        }
        self.recorded
    }
}

impl std::ops::Deref for FrameEncoder {
    type Target = wgpu::CommandEncoder;

    fn deref(&self) -> &Self::Target {
        &self.encoder
    }
}

impl std::ops::DerefMut for FrameEncoder {
    fn deref_mut(&mut self) -> &mut Self::Target {
        &mut self.encoder
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{GpuConfig, ShaderSource, can_tests_draw};

    #[test]
    fn the_place_names_the_passes_that_may_not_be_done() {
        let passes = ["depth", "shadows", "surfaces", "fog", "ui"];
        let place = describe_place(&passes, 4);
        assert!(place.contains("come to the pass 'ui'"), "{place}");
        assert!(place.ends_with("'fog', 'surfaces', 'shadows'"), "{place}");
        assert!(describe_place(&passes, 0).contains("'depth', the first"));
    }

    #[test]
    fn a_stop_is_remembered_for_some_days() {
        let folder = tempfile::tempdir().unwrap();
        let record = StopRecord::new(folder.path());
        assert!(!record.is_recent());
        record.renew();
        assert!(record.is_recent());
        let long_ago = SystemTime::now() - StopRecord::REMEMBERED_FOR;
        let file = std::fs::File::options().write(true).open(&record.0);
        file.unwrap().set_modified(long_ago).unwrap();
        assert!(!record.is_recent());
        record.renew();
        assert!(record.is_recent(), "a stop renews it");
    }

    #[test]
    fn a_frame_that_the_card_did_not_run_is_found() {
        if !can_tests_draw() {
            return;
        }
        let config = GpuConfig {
            validation: true,
            shaders: ShaderSource::Cooked(Box::new(|_| unreachable!())),
            cache_folder: None,
        };
        let gpu = Gpu::open(config).unwrap();
        let marks = Arc::new(PassMarks::new(&gpu.device).unwrap().unwrap());
        let record = || {
            let mut encoder = FrameEncoder::new(&gpu.device, Some(Arc::clone(&marks)));
            encoder.end_pass("depth");
            encoder.end_pass("fog");
            encoder.finish()
        };
        for _ in 0..2 * REMEMBERED_FRAMES {
            gpu.queue.submit(record());
            gpu.poll(wgpu::PollType::wait_indefinitely()).unwrap();
            assert!(marks.describe().ends_with("end of its last frame"));
        }
        let forgotten = record();
        let place = marks.describe();
        assert!(place.contains("come to the pass 'depth'"), "{place}");
        drop(forgotten);
        gpu.check().unwrap();
    }
}
