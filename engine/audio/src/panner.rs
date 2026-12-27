use std::array;

use plana_core::math::Vec3;

use crate::headphones::{EarFilter, HeadphoneFilters, MAX_DELAY_FRAMES, TAPS};
use crate::stream::SMOOTHING_FRAMES;
use crate::{CHANNELS, Frame};

const BLOCK_FRAMES: usize = 32;
const SMOOTHING_BLOCKS: u32 = SMOOTHING_FRAMES / BLOCK_FRAMES as u32;
/// A cubic read between two frames also needs the one before and the one after them, so a sound is heard this much later
/// than its delay.
const CUBIC_READ_FRAMES: usize = 2;
const MONO_HISTORY_FRAMES: usize = MAX_DELAY_FRAMES as usize + CUBIC_READ_FRAMES + 1;
const EAR_HISTORY_FRAMES: usize = TAPS - 1;

type MonoFrames = [f32; MONO_HISTORY_FRAMES + BLOCK_FRAMES];

struct Ear {
    filter: EarFilter,
    delay_frames: f32,
    delayed: [f32; EAR_HISTORY_FRAMES + BLOCK_FRAMES],
}

struct HeadphoneState {
    mono: MonoFrames,
    ears: [Ear; CHANNELS],
}

/// Places one stream around the listener: by left and right volume for speakers, by head-related filters for headphones.
#[derive(Default)]
pub struct SpatialPanner {
    direction: Vec3,
    target: Vec3,
    blocks_to_target: u32,
    is_heard: bool,
    headphones: Option<Box<HeadphoneState>>,
}

/// The value between `around[1]` and `around[2]`, `blend` of the way.
fn read_cubic(around: [f32; 4], blend: f32) -> f32 {
    let [a, b, c, d] = around;
    let slope = 0.5 * (c - a);
    let bend = a - 2.5 * b + 2.0 * c - 0.5 * d;
    let twist = 1.5 * (b - c) + 0.5 * (d - a);
    b + blend * (slope + blend * (bend + blend * twist))
}

impl SpatialPanner {
    /// A unit vector in the listener's axes, or zero for a sound without a direction.
    pub fn set_direction(&mut self, direction: Vec3) {
        if direction != self.target {
            self.target = direction;
            self.blocks_to_target = if self.is_heard { SMOOTHING_BLOCKS } else { 1 };
        }
    }

    /// `filters` are those of the headphones, or `None` for speakers.
    pub fn process(&mut self, frames: &mut [Frame], filters: Option<&HeadphoneFilters>) {
        for block in frames.chunks_mut(BLOCK_FRAMES) {
            if self.is_heard && filters.is_some() != self.headphones.is_some() {
                self.headphones = filters.map(|f| HeadphoneState::at(f, self.direction));
            }
            let mut pan_before = self.direction.x;
            let moves = self.blocks_to_target > 0;
            if moves {
                self.direction += (self.target - self.direction) / self.blocks_to_target as f32;
                self.blocks_to_target -= 1;
            }
            if !self.is_heard {
                self.is_heard = true;
                pan_before = self.direction.x;
                self.headphones = filters.map(|f| HeadphoneState::at(f, self.direction));
            }
            match (&mut self.headphones, filters) {
                (Some(state), Some(filters)) => {
                    if moves {
                        state.set_filters(&filters.at(self.direction));
                    }
                    state.process(block);
                }
                _ => pan(block, pan_before, self.direction.x),
            }
        }
    }
}

fn pan(block: &mut [Frame], before: f32, after: f32) {
    let step = (after - before) / block.len() as f32;
    for (index, frame) in block.iter_mut().enumerate() {
        let pan = before + step * (index + 1) as f32;
        frame[0] *= (1.0 - pan).clamp(0.0, 1.0);
        frame[1] *= (1.0 + pan).clamp(0.0, 1.0);
    }
}

impl HeadphoneState {
    fn at(filters: &HeadphoneFilters, direction: Vec3) -> Box<Self> {
        Box::new(Self {
            mono: [0.0; _],
            ears: filters.at(direction).map(|filter| Ear {
                delay_frames: filter.delay_frames,
                filter,
                delayed: [0.0; _],
            }),
        })
    }

    fn set_filters(&mut self, filters: &[EarFilter; CHANNELS]) {
        for (ear, filter) in self.ears.iter_mut().zip(filters) {
            ear.filter = *filter;
        }
    }

    fn process(&mut self, block: &mut [Frame]) {
        for (mono, [left, right]) in self.mono[MONO_HISTORY_FRAMES..].iter_mut().zip(&*block) {
            *mono = 0.5 * (left + right);
        }
        let [left, right] =
            array::from_fn(|index| self.ears[index].process(&self.mono, block.len()));
        for (frame, heard) in block.iter_mut().zip(left.into_iter().zip(right)) {
            *frame = heard.into();
        }
        self.mono
            .copy_within(block.len()..block.len() + MONO_HISTORY_FRAMES, 0);
    }
}

impl Ear {
    fn process(&mut self, mono: &MonoFrames, frame_count: usize) -> [f32; BLOCK_FRAMES] {
        let delay_step = (self.filter.delay_frames - self.delay_frames) / frame_count as f32;
        let new_frames = &mut self.delayed[EAR_HISTORY_FRAMES..][..frame_count];
        for (index, delayed) in new_frames.iter_mut().enumerate() {
            self.delay_frames += delay_step;
            let newest = MONO_HISTORY_FRAMES - CUBIC_READ_FRAMES + index;
            let read_at = (newest as f32 - self.delay_frames).max(1.0);
            let whole = read_at as usize;
            let around = array::from_fn(|offset| mono[whole - 1 + offset]);
            *delayed = read_cubic(around, read_at - whole as f32);
        }
        self.delay_frames = self.filter.delay_frames;
        // Always whole blocks, one tap at a time: the compiler turns this into SIMD.
        let mut heard = [0.0; BLOCK_FRAMES];
        for (tap, gain) in self.filter.taps.iter().enumerate() {
            let source = &self.delayed[EAR_HISTORY_FRAMES - tap..][..BLOCK_FRAMES];
            for (sum, sample) in heard.iter_mut().zip(source) {
                *sum += gain * sample;
            }
        }
        self.delayed
            .copy_within(frame_count..frame_count + EAR_HISTORY_FRAMES, 0);
        heard
    }
}
