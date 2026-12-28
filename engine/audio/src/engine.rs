use std::collections::BTreeMap;
use std::sync::Arc;

use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::NamedEnum;

use crate::cue::SoundCategory;
use crate::headphones::HeadphoneFilters;
use crate::limiter::MixLimiter;
use crate::low_pass::LowPass;
use crate::output::{AudioDevice, Output};
use crate::reverb::Reverb;
use crate::sound::Sound;
use crate::spatial::SpatialMix;
use crate::stream::{Playback, Stream};
use crate::{CHANNELS, Frame};

/// How many frames go through the streams, the effects and the sum at a time.
const BLOCK_FRAMES: usize = 480;

#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct StreamHandle(u32);

/// Mixes the streams that play, tick by tick, with or without a device that listens.
pub struct AudioEngine {
    streams: BTreeMap<StreamHandle, Stream>,
    opened_count: u32,
    category_gains: [f32; SoundCategory::ALL.len()],
    master_gain: f32,
    headphone_filters: Option<HeadphoneFilters>,
    headphones: bool,
    room: Reverb,
    limiter: MixLimiter,
    clock_frames: u64,
    mixed: Vec<Frame>,
    recording: Option<Vec<Frame>>,
    output: Option<Output>,
}

fn add(sum: &mut [Frame], frames: &[Frame]) {
    for (sum, sample) in sum.as_flattened_mut().iter_mut().zip(frames.as_flattened()) {
        *sum += sample;
    }
}

impl AudioEngine {
    /// Without filters, `set_headphones` changes nothing.
    pub fn new(headphone_filters: Option<HeadphoneFilters>) -> Self {
        Self {
            streams: BTreeMap::new(),
            opened_count: 0,
            category_gains: [1.0; _],
            master_gain: 1.0,
            headphone_filters,
            headphones: false,
            room: Reverb::default(),
            limiter: MixLimiter::default(),
            clock_frames: 0,
            mixed: Vec::new(),
            recording: None,
            output: None,
        }
    }

    /// A new stream, which `play` starts.
    pub fn open_stream(
        &mut self,
        sound: &Arc<Sound>,
        category: SoundCategory,
        name: &str,
    ) -> Result<StreamHandle> {
        let stream =
            Stream::new(name, category, sound).context(format!("audio stream '{name}'"))?;
        self.opened_count += 1;
        let handle = StreamHandle(self.opened_count);
        self.streams.insert(handle, stream);
        Ok(handle)
    }

    pub fn close_stream(&mut self, handle: StreamHandle) {
        self.streams.remove(&handle);
    }

    fn stream(&mut self, handle: StreamHandle, command: &str) -> Option<&mut Stream> {
        let found = self.streams.get_mut(&handle);
        if found.is_none() {
            log::warn!("cannot {command} audio stream {}: it is not open", handle.0);
        }
        found
    }

    /// Starts `delay_frames` from now; a stream that has ended starts from the beginning.
    pub fn play(&mut self, handle: StreamHandle, delay_frames: u64) {
        let from_clock_frame = self.clock_frames + delay_frames;
        if let Some(stream) = self.stream(handle, "play") {
            if stream.playback == Playback::AtEnd {
                stream.seek(0);
            }
            stream.playback = Playback::Playing { from_clock_frame };
        }
    }

    pub fn pause(&mut self, handle: StreamHandle) {
        if let Some(stream) = self.stream(handle, "pause")
            && stream.playback != Playback::AtEnd
        {
            stream.playback = Playback::Paused;
        }
    }

    pub fn seek_to_frame(&mut self, handle: StreamHandle, frame: u64) {
        if let Some(stream) = self.stream(handle, "seek") {
            stream.seek(frame);
            if stream.playback == Playback::AtEnd {
                stream.playback = Playback::Paused;
            }
        }
    }

    pub fn set_stream_mix(&mut self, handle: StreamHandle, mix: SpatialMix) {
        if let Some(stream) = self.stream(handle, "set the mix of") {
            stream.set_mix(mix);
        }
    }

    pub fn set_stream_low_pass(&mut self, handle: StreamHandle, cutoff_hz: f32) {
        if let Some(stream) = self.stream(handle, "filter")
            && cutoff_hz > 0.0
        {
            match &mut stream.low_pass {
                Some(low_pass) => low_pass.set_cutoff(cutoff_hz),
                None => stream.low_pass = Some(LowPass::new(cutoff_hz)),
            }
        }
    }

    /// The stream is heard with the reverb of the room.
    pub fn set_stream_through_effects(&mut self, handle: StreamHandle) {
        if let Some(stream) = self.stream(handle, "add effects to") {
            stream.to_effects = true;
        }
    }

    pub fn set_stream_looping(&mut self, handle: StreamHandle, looping: bool) {
        if let Some(stream) = self.stream(handle, "loop") {
            stream.is_looping = looping;
        }
    }

    pub fn is_playing(&self, handle: StreamHandle) -> bool {
        self.streams
            .get(&handle)
            .is_some_and(|stream| self.plays_now(stream))
    }
    fn plays_now(&self, stream: &Stream) -> bool {
        matches!(stream.playback, Playback::Playing { from_clock_frame }
            if from_clock_frame <= self.clock_frames)
    }
    pub fn is_at_end(&self, handle: StreamHandle) -> bool {
        self.streams
            .get(&handle)
            .is_some_and(|stream| stream.playback == Playback::AtEnd)
    }
    /// The frame of its sound that a stream plays next.
    pub fn stream_cursor_frames(&self, handle: StreamHandle) -> u64 {
        self.streams.get(&handle).map_or(0, Stream::cursor)
    }
    pub fn stream_length_frames(&self, handle: StreamHandle) -> u64 {
        self.streams
            .get(&handle)
            .map_or(0, |stream| stream.sound.frame_count())
    }
    pub fn stream_count(&self) -> usize {
        self.streams.len()
    }

    pub fn set_category_gain(&mut self, category: SoundCategory, gain: f32) {
        self.category_gains[category as usize] = gain;
    }
    pub fn set_master_gain(&mut self, gain: f32) {
        self.master_gain = gain;
    }
    /// On, a stream with a direction is placed all around the head; off, between the left and right speaker.
    pub fn set_headphones(&mut self, headphones: bool) {
        self.headphones = headphones;
    }
    pub fn set_effects_reverb(&mut self, decay_sec: f32, wet_gain: f32) {
        self.room.set(decay_sec, wet_gain);
    }

    /// Mixes the next frames, and hands them to the device and the recording if there are any.
    pub fn mix(&mut self, frame_count: u32) -> &[Frame] {
        self.mixed.clear();
        self.mixed.resize(frame_count as usize, [0.0; CHANNELS]);
        let headphones = self.headphone_filters.as_ref().filter(|_| self.headphones);
        let mut heard = [[0.0; CHANNELS]; BLOCK_FRAMES];
        for block in self.mixed.chunks_mut(BLOCK_FRAMES) {
            let mut to_effects = [[0.0; CHANNELS]; BLOCK_FRAMES];
            let to_effects = &mut to_effects[..block.len()];
            for stream in self.streams.values_mut() {
                let heard = &mut heard[..block.len()];
                heard.fill([0.0; CHANNELS]);
                let category_gain = self.category_gains[stream.category as usize];
                if stream.render(self.clock_frames, category_gain, headphones, heard) {
                    add(if stream.to_effects { to_effects } else { block }, heard);
                }
            }
            self.room.process(to_effects);
            add(block, to_effects);
            self.clock_frames += block.len() as u64;
        }
        for sample in self.mixed.as_flattened_mut() {
            *sample *= self.master_gain;
        }
        self.limiter.apply(&mut self.mixed);

        if let Some(recording) = &mut self.recording {
            recording.extend(&self.mixed);
        }
        let written = self.output.as_mut().map(|output| output.write(&self.mixed));
        self.close_failed_output(written);
        &self.mixed
    }

    pub fn clock_frames(&self) -> u64 {
        self.clock_frames
    }

    /// Keeps a copy of all sound mixed from here on, until `take_recording`.
    pub fn start_recording(&mut self) {
        self.recording = Some(Vec::new());
    }
    pub fn take_recording(&mut self) -> Vec<Frame> {
        self.recording.take().unwrap_or_default()
    }

    /// Lets a device play the mix from here on, after `prefill_frames` of silence. What is mixed while
    /// `capacity_frames` wait for it is dropped.
    pub fn start_output(
        &mut self,
        device: Box<dyn AudioDevice>,
        capacity_frames: u32,
        prefill_frames: u32,
    ) -> Result<()> {
        self.output = Some(Output::new(device, capacity_frames, prefill_frames)?);
        Ok(())
    }
    pub fn has_output(&self) -> bool {
        self.output.is_some()
    }

    /// False without a device.
    pub fn plays_on_headphones(&self) -> bool {
        self.output.as_ref().is_some_and(Output::is_headphones)
    }

    /// The device plays what it has and gets no more until `resume_output`.
    pub fn suspend_output(&mut self) {
        if let Some(output) = &mut self.output {
            output.is_suspended = true;
        }
    }
    /// Goes on after silence that fills up what waits for the device to `refill_frames`.
    pub fn resume_output(&mut self, refill_frames: u32) {
        let resumed = self
            .output
            .as_mut()
            .map(|output| output.resume(refill_frames));
        self.close_failed_output(resumed);
    }

    /// How much sound waits for the device; `None` when no device follows the mix.
    pub fn buffered_output_frames(&self) -> Option<u64> {
        let output = self.output.as_ref().filter(|output| !output.is_suspended);
        output.map(Output::buffered_frames)
    }

    fn close_failed_output(&mut self, used: Option<Result<()>>) {
        if let Some(Err(error)) = used {
            log::warn!("The audio device stopped: {error}");
            self.output = None;
        }
    }

    pub fn inspect(&self) -> Json {
        let streams: Vec<Json> = self
            .streams
            .iter()
            .map(|(handle, stream)| {
                let category_gain = self.category_gains[stream.category as usize];
                json_object! {
                    "handle": handle.0,
                    "name": stream.name.as_str(),
                    "category": stream.category.name(),
                    "source": stream.sound.format(),
                    "playing": self.plays_now(stream),
                    "cursor_frames": stream.cursor(),
                    "length_frames": stream.sound.frame_count(),
                    "gain": stream.mix.gain * category_gain,
                    "pan": stream.mix.direction.x,
                    "low_pass_hz": stream.low_pass.as_ref().map_or(0.0, LowPass::cutoff_hz),
                    "through_effects": stream.to_effects,
                    "looping": stream.is_looping,
                }
            })
            .collect();
        json_object! {
            "headphones": self.headphones && self.headphone_filters.is_some(),
            "codec": opus::version(),
            "output": self.inspect_output(),
            "effects_reverb": json_object! {
                "decay_sec": self.room.decay_sec(),
                "wet_gain": self.room.wet_gain(),
            },
            "sample_rate": AUDIO_SAMPLE_RATE_HZ,
            "channels": CHANNELS as u64,
            "clock_frames": self.clock_frames,
            "streams": streams,
        }
    }

    /// Null while there is no speaker.
    pub fn inspect_output(&self) -> Json {
        let Some(output) = &self.output else {
            return Json::Null;
        };
        let buffered = output.buffered_frames();
        json_object! {
            "capacity_frames": output.capacity_frames,
            "buffered_frames": buffered,
            "played_frames": output.queued_total_frames.saturating_sub(buffered),
            "underruns": output.underruns,
            "overflow_frames": output.overflow_frames,
            "is_headphones": output.is_headphones(),
            "suspended": output.is_suspended,
            "refill_frames": output.refill_frames,
        }
    }
}
