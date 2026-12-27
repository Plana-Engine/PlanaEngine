use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::error::Result;
use plana_platform::speaker::Speaker;

use crate::Frame;

pub const MIN_TARGET_BUFFERED_FRAMES: u32 = AUDIO_SAMPLE_RATE_HZ / 20;
const TARGET_BUFFERED_TICKS: f64 = 3.0;

/// How much sound should wait for the device: three ticks, and at least 50 ms.
pub fn target_buffered_frames(tick_sec: f64) -> u32 {
    const ROUNDING_ERROR_FRAMES: f64 = 1.0e-6;
    let tick_frames = tick_sec.max(0.0) * f64::from(AUDIO_SAMPLE_RATE_HZ);
    let wanted = (TARGET_BUFFERED_TICKS * tick_frames - ROUNDING_ERROR_FRAMES).ceil();
    MIN_TARGET_BUFFERED_FRAMES.max(wanted as u32)
}

/// Steers the ticks by the sound that waits for the device, so that it neither runs out nor grows.
#[derive(Clone, Copy, Debug)]
pub struct Pacer {
    pub target_buffered_frames: u32,
    pub dead_zone_frames: u32,
}

impl Default for Pacer {
    fn default() -> Self {
        Self {
            target_buffered_frames: MIN_TARGET_BUFFERED_FRAMES,
            dead_zone_frames: 0,
        }
    }
}

impl Pacer {
    const GAIN: f64 = 0.05;
    pub const MAX_ADJUST: f64 = 0.02;

    /// What the time between two frames is multiplied with.
    pub fn scale(&self, buffered_frames: u64) -> f64 {
        let target = f64::from(self.target_buffered_frames.max(1));
        let missing = target - buffered_frames as f64;
        let dead_zone = f64::from(self.dead_zone_frames);
        let error = (missing - missing.clamp(-dead_zone, dead_zone)) / target;
        1.0 + (error * Self::GAIN).clamp(-Self::MAX_ADJUST, Self::MAX_ADJUST)
    }
}

/// Plays what is queued, one frame after the other, and silence when there is nothing.
pub trait AudioDevice: 'static {
    fn queued_frames(&self) -> u64;
    fn queue(&mut self, frames: &[Frame]) -> Result<()>;
}

impl AudioDevice for Speaker {
    fn queued_frames(&self) -> u64 {
        Self::queued_frames(self)
    }
    fn queue(&mut self, frames: &[Frame]) -> Result<()> {
        Self::queue(self, frames)
    }
}

/// The device that hears the mix, and what became of the mix on its way there.
pub struct Output {
    device: Box<dyn AudioDevice>,
    pub capacity_frames: u64,
    pub is_suspended: bool,
    pub queued_total_frames: u64,
    /// Mixed while the device had more than enough, and never heard.
    pub overflow_frames: u64,
    /// How often the device had played everything before the next frames came.
    pub underruns: u64,
    pub refill_frames: u64,
}

impl Output {
    pub fn new(
        device: Box<dyn AudioDevice>,
        capacity_frames: u32,
        prefill_frames: u32,
    ) -> Result<Self> {
        let mut output = Self {
            device,
            capacity_frames: capacity_frames.into(),
            is_suspended: false,
            queued_total_frames: 0,
            overflow_frames: 0,
            underruns: 0,
            refill_frames: 0,
        };
        output.fill_up_to(prefill_frames)?;
        Ok(output)
    }

    pub fn buffered_frames(&self) -> u64 {
        self.device.queued_frames()
    }

    pub fn write(&mut self, frames: &[Frame]) -> Result<()> {
        if self.is_suspended {
            return Ok(());
        }
        let buffered = self.buffered_frames();
        self.underruns += u64::from(buffered == 0 && self.queued_total_frames > 0);
        let free = self.capacity_frames.saturating_sub(buffered);
        let count = frames.len().min(free as usize);
        self.overflow_frames += (frames.len() - count) as u64;
        self.queue(&frames[..count])
    }

    pub fn resume(&mut self, refill_frames: u32) -> Result<()> {
        if !std::mem::take(&mut self.is_suspended) {
            return Ok(());
        }
        self.refill_frames += self.fill_up_to(refill_frames)?;
        Ok(())
    }

    fn fill_up_to(&mut self, frames: u32) -> Result<u64> {
        let wanted = u64::from(frames).min(self.capacity_frames);
        let missing = wanted.saturating_sub(self.buffered_frames());
        self.queue(&vec![[0.0; 2]; missing as usize])?;
        Ok(missing)
    }

    fn queue(&mut self, frames: &[Frame]) -> Result<()> {
        self.queued_total_frames += frames.len() as u64;
        self.device.queue(frames)
    }
}
