//! A film as a folder: every frame as a picture, the sound, and `movie.json`, which tells how they belong together.
//! `scripts/capture/encode_movie.py` makes an MP4 of it.

use std::path::{Path, PathBuf};

use plana_audio::{Frame, encode_wav_pcm16};
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::{AUDIO_SAMPLE_RATE_HZ, bail, json_object};
use plana_platform::disk::{path_text, write_file_atomic};
use plana_render::Picture;

use plana_pictures::file::save_png;

const SOUND_FILE: &str = "audio.wav";
const SOUND_CHANNELS: usize = size_of::<Frame>() / size_of::<f32>();

pub struct FilmFolder {
    folder: PathBuf,
    frame_sec: f64,
    frame_count: u64,
    movie: Json,
}

impl FilmFolder {
    /// The folder must be empty or new, so that two films never mix.
    pub fn create(folder: &Path, frame_sec: f64) -> Result<Self> {
        let cannot_write = |error: std::io::Error| {
            let message = format!("{}: {error}", path_text(folder));
            Error::new(ErrorCode::IoFailed, message)
        };
        std::fs::create_dir_all(folder).map_err(cannot_write)?;
        let mut files = std::fs::read_dir(folder).map_err(cannot_write)?;
        if files.next().is_some() {
            let message = format!(
                "{}: the folder already holds files; name a new one",
                path_text(folder)
            );
            return Err(Error::new(ErrorCode::Refused, message));
        }
        Ok(Self {
            folder: folder.to_owned(),
            frame_sec,
            frame_count: 0,
            movie: Json::Null,
        })
    }

    pub fn frame_sec(&self) -> f64 {
        self.frame_sec
    }
    pub fn frame_count(&self) -> u64 {
        self.frame_count
    }

    /// `taken_of` is asked for the first picture only: it says what the film was taken of.
    pub fn add(&mut self, picture: &Picture, taken_of: impl FnOnce() -> Json) -> Result<()> {
        let file = self
            .folder
            .join(format!("frame_{:06}.png", self.frame_count));
        self.frame_count += 1;
        if self.frame_count > 1 {
            return save_png(&file, picture, None);
        }
        let taken = taken_of();
        save_png(&file, picture, Some(&taken))?;
        self.movie = json_object! {
            "FrameRate": 1.0 / self.frame_sec,
            "Width": picture.width,
            "Height": picture.height,
            "FramePattern": "frame_%06d.png",
            "AudioPath": SOUND_FILE,
            "AudioSampleRate": AUDIO_SAMPLE_RATE_HZ,
            "AudioChannels": SOUND_CHANNELS as u64,
            "CaptureMetadata": taken,
        };
        Ok(())
    }

    /// The sound is cut or gets silence at its end until it is as long as the pictures: the ticks mix it, so it can be
    /// a tick longer or shorter.
    pub fn finish(mut self, mut sound: Vec<Frame>) -> Result<()> {
        if self.frame_count == 0 {
            bail!("{}: the film has no frame", path_text(&self.folder));
        }
        let length_sec = self.frame_count as f64 * self.frame_sec;
        let sound_frames = (length_sec * f64::from(AUDIO_SAMPLE_RATE_HZ)).round() as usize;
        sound.resize(sound_frames, Frame::default());
        plana_platform::disk::write_file_atomic(
            &self.folder.join(SOUND_FILE),
            &encode_wav_pcm16(&sound)?,
        )?;
        self.movie.set("FrameCount", self.frame_count);
        self.movie.set("AudioFrameCount", sound_frames as u64);
        let movie = self.movie.to_canonical_text();
        write_file_atomic(&self.folder.join("movie.json"), movie.as_bytes())
    }
}
