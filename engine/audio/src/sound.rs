use hound::{SampleFormat, WavReader};
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::bail;
use plana_core::error::Result;

use crate::Frame;
use crate::paudio::{self, OpusPackets, OpusReader};

/// A sound file in memory, for any number of streams that play it.
pub struct Sound(Data);

enum Data {
    Pcm(Vec<Frame>),
    Opus(OpusPackets),
}

impl Sound {
    /// Takes a cooked sound, or a WAV file that is not cooked yet.
    pub fn parse(bytes: Vec<u8>) -> Result<Self> {
        if bytes.is_empty() {
            bail!("no data");
        }
        if paudio::is_container(&bytes) {
            return Ok(Self(Data::Opus(OpusPackets::parse(bytes)?)));
        }
        match read_wav(&bytes) {
            Ok(frames) => Ok(Self(Data::Pcm(frames))),
            Err(error) => bail!("unsupported or corrupt data: {error}"),
        }
    }

    pub fn frame_count(&self) -> u64 {
        match &self.0 {
            Data::Pcm(frames) => frames.len() as u64,
            Data::Opus(packets) => packets.frame_count,
        }
    }

    pub(crate) fn format(&self) -> &'static str {
        match &self.0 {
            Data::Pcm(_) => "wav",
            Data::Opus(_) => "paudio",
        }
    }
}

fn read_wav(bytes: &[u8]) -> hound::Result<Vec<Frame>> {
    let mut reader = WavReader::new(bytes)?;
    let spec = reader.spec();
    // A file that is cut off plays as far as it goes.
    let samples: Vec<f32> = match spec.sample_format {
        SampleFormat::Float => reader
            .samples::<f32>()
            .map_while(std::result::Result::ok)
            // One that is not finite would stay in the reverb for ever.
            .map(|sample| if sample.is_finite() { sample } else { 0.0 })
            .collect(),
        SampleFormat::Int => {
            let scale = 0.5_f32.powi(i32::from(spec.bits_per_sample) - 1);
            let samples = reader.samples::<i32>().map_while(std::result::Result::ok);
            samples.map(|sample| sample as f32 * scale).collect()
        }
    };
    let frames: Vec<Frame> = match spec.channels {
        1 => samples.into_iter().map(|sample| [sample; 2]).collect(),
        2 => samples.as_chunks().0.to_vec(),
        _ => return Err(hound::Error::Unsupported),
    };
    if frames.is_empty() || spec.sample_rate == 0 {
        return Err(hound::Error::FormatError("it holds no sound"));
    }
    Ok(if spec.sample_rate == AUDIO_SAMPLE_RATE_HZ {
        frames
    } else {
        resample(&frames, spec.sample_rate)
    })
}

fn resample(frames: &[Frame], from_rate_hz: u32) -> Vec<Frame> {
    let step = f64::from(from_rate_hz) / f64::from(AUDIO_SAMPLE_RATE_HZ);
    let count = (frames.len() as f64 / step) as usize;
    let last = frames.len() - 1;
    (0..count)
        .map(|index| {
            let at = index as f64 * step;
            let before = (at as usize).min(last);
            let blend = at.fract() as f32;
            let (before, after) = (frames[before], frames[(before + 1).min(last)]);
            [0, 1].map(|channel| before[channel] + (after[channel] - before[channel]) * blend)
        })
        .collect()
}

/// Where a stream is in its sound.
pub struct SoundReader {
    cursor: u64,
    opus: Option<OpusReader>,
}

impl SoundReader {
    pub fn new(sound: &Sound) -> Result<Self> {
        let opus = match &sound.0 {
            Data::Pcm(_) => None,
            Data::Opus(packets) => Some(OpusReader::new(packets)?),
        };
        Ok(Self { cursor: 0, opus })
    }

    pub fn cursor(&self) -> u64 {
        self.cursor
    }

    pub fn seek(&mut self, sound: &Sound, frame: u64) -> Result<()> {
        self.cursor = frame.min(sound.frame_count());
        match (&sound.0, &mut self.opus) {
            (Data::Opus(packets), Some(opus)) => opus.seek(packets, self.cursor),
            _ => Ok(()),
        }
    }

    /// Gives how many frames were left to fill `out` with.
    pub fn read(&mut self, sound: &Sound, out: &mut [Frame]) -> usize {
        let left = (sound.frame_count() - self.cursor) as usize;
        let count = left.min(out.len());
        let out = &mut out[..count];
        let count = match (&sound.0, &mut self.opus) {
            (Data::Pcm(frames), _) => {
                out.copy_from_slice(&frames[self.cursor as usize..][..count]);
                count
            }
            (Data::Opus(packets), Some(opus)) => opus.read(packets, self.cursor, out),
            (Data::Opus(_), None) => 0,
        };
        self.cursor += count as u64;
        count
    }
}
