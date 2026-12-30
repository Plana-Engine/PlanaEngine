//! Which pass the graphics card is at, so that a lost device can say where the card stopped.

use std::collections::VecDeque;
use std::sync::{Arc, Mutex, PoisonError};

use crate::vulkan::MarkBuffer;

/// More than the frames in flight have.
const REMEMBERED_PASSES: usize = 512;

/// The newest passes that were recorded. The newest has the highest number, and numbers start again after `u32::MAX`.
#[derive(Default)]
struct RecordedPasses {
    names: VecDeque<&'static str>,
    newest: u32,
}

impl RecordedPasses {
    fn add(&mut self, pass: &'static str) -> u32 {
        if self.names.len() == REMEMBERED_PASSES {
            self.names.pop_front();
        }
        self.names.push_back(pass);
        self.newest = self.newest.wrapping_add(1);
        self.newest
    }

    /// The pass that ran after this one.
    fn after(&self, number: u32) -> Option<&'static str> {
        let later = self.newest.wrapping_sub(number) as usize;
        let place = self.names.len().checked_sub(later)?;
        self.names.get(place).copied()
    }

    /// `finished` and `reached`: the last pass that the card was done with, and the last that it had gone past to begin
    /// what comes next.
    fn describe(&self, finished: u32, reached: u32) -> String {
        if finished == self.newest {
            return "The graphics card had finished every pass, so it stopped outside of them"
                .to_owned();
        }
        let Some(first) = self.after(finished) else {
            return "It is not known where the graphics card stopped".to_owned();
        };
        match self.after(reached) {
            Some(last) if last != first => {
                format!(
                    "The graphics card stopped in the pass '{first}' or one up to '{last}', which had begun"
                )
            }
            _ => format!("The graphics card stopped in the pass '{first}'"),
        }
    }
}

pub(crate) struct PassMarks {
    buffer: MarkBuffer,
    passes: Mutex<RecordedPasses>,
}

impl PassMarks {
    pub fn new(buffer: MarkBuffer) -> Self {
        Self {
            buffer,
            passes: Mutex::default(),
        }
    }

    pub fn describe(&self) -> String {
        let marks = self.buffer.read();
        let passes = self.passes.lock().unwrap_or_else(PoisonError::into_inner);
        passes.describe(marks.finished, marks.reached)
    }
}

/// Records the commands of a frame, pass after pass.
pub struct FrameEncoder {
    device: wgpu::Device,
    encoder: wgpu::CommandEncoder,
    /// Run before those of the encoder.
    recorded: Vec<wgpu::CommandBuffer>,
    marks: Option<Arc<PassMarks>>,
}

impl FrameEncoder {
    pub(crate) fn new(device: &wgpu::Device, marks: Option<Arc<PassMarks>>) -> Self {
        Self {
            encoder: device.create_command_encoder(&wgpu::CommandEncoderDescriptor::default()),
            device: device.clone(),
            recorded: Vec::new(),
            marks,
        }
    }

    /// What was recorded since the last pass was this one.
    pub(crate) fn end_pass(&mut self, pass: &'static str) {
        let Some(marks) = &self.marks else { return };
        let mut passes = marks.passes.lock().unwrap_or_else(PoisonError::into_inner);
        let number = passes.add(pass);
        drop(passes);
        let mark = marks.buffer.mark(&self.device, number);
        self.run_next(mark);
    }

    /// After what was recorded until now.
    pub fn run_next(&mut self, commands: wgpu::CommandBuffer) {
        let description = wgpu::CommandEncoderDescriptor::default();
        let next = self.device.create_command_encoder(&description);
        let before = std::mem::replace(&mut self.encoder, next);
        self.recorded.extend([before.finish(), commands]);
    }

    pub fn finish(mut self) -> Vec<wgpu::CommandBuffer> {
        self.recorded.push(self.encoder.finish());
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

    fn recorded(first: u32, names: &[&'static str]) -> RecordedPasses {
        let mut passes = RecordedPasses {
            newest: first.wrapping_sub(1),
            ..Default::default()
        };
        for name in names {
            passes.add(name);
        }
        passes
    }

    #[test]
    fn the_first_unfinished_pass_is_named() {
        let passes = recorded(1, &["depth", "surfaces", "fog", "ui"]);
        assert!(passes.describe(1, 1).ends_with("in the pass 'surfaces'"));
        let several = passes.describe(1, 2);
        assert!(
            several.contains("'surfaces' or one up to 'fog'"),
            "{several}"
        );
        assert!(passes.describe(0, 0).ends_with("'depth'"));
        assert!(passes.describe(4, 4).contains("finished every pass"));
    }

    #[test]
    fn numbers_may_start_again() {
        let passes = recorded(u32::MAX, &["depth", "surfaces", "fog"]);
        assert!(passes.describe(u32::MAX, u32::MAX).ends_with("'surfaces'"));
        assert!(passes.describe(0, 0).ends_with("'fog'"));
    }

    #[test]
    fn a_pass_that_was_forgotten_is_not_guessed() {
        let mut passes = recorded(1, &["depth"]);
        for _ in 0..REMEMBERED_PASSES {
            passes.add("fog");
        }
        assert!(passes.describe(0, 0).contains("not known"));
        assert!(passes.describe(1, 1).ends_with("'fog'"));
    }
}
