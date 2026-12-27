//! `--write-movie`: every frame as a picture, with the sound of the game, each frame the same length however long it
//! takes to draw.

use std::cell::Cell;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use log::info;
use plana_agent::EditorCommands;
use plana_agent::picture_file::save_png;
use plana_audio::{Frame, write_wav_pcm16};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::{AUDIO_SAMPLE_RATE_HZ, bail, json_object};
use plana_platform::disk::{path_text, write_file_atomic};
use plana_render::Picture;
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::{FrameEnd, FrameRecording};
use plana_runtime::sounds::Audio;

const DEFAULT_LENGTH_SEC: f64 = 15.0;
const SOUND_FILE: &str = "audio.wav";
const SOUND_CHANNELS: usize = size_of::<Frame>() / size_of::<f32>();

pub struct Film {
    folder: PathBuf,
    frame_sec: f64,
    frame_count: u64,
}

impl Film {
    /// The folder must be empty or new, so that two runs never mix.
    pub fn new(folder: &Path, frames: Option<u64>, config: &RuntimeConfig) -> Result<Self> {
        let frame_sec = config
            .fixed_frame_sec()
            .unwrap_or_else(|| 1.0 / f64::from(config.tick_hz));
        let usual = (DEFAULT_LENGTH_SEC / frame_sec).round() as u64;
        let frame_count = frames.unwrap_or(usual);
        if frame_count == 0 {
            bail!("--write-movie needs --frames of 1 or more");
        }
        let cannot_write = |error: std::io::Error| {
            let message = format!("--write-movie {}: {error}", path_text(folder));
            Error::new(ErrorCode::IoFailed, message)
        };
        std::fs::create_dir_all(folder).map_err(cannot_write)?;
        let mut files = std::fs::read_dir(folder).map_err(cannot_write)?;
        if files.next().is_some() {
            let message = format!(
                "--write-movie {}: the folder already holds files; name a new one",
                path_text(folder)
            );
            return Err(Error::new(ErrorCode::Refused, message));
        }
        Ok(Self {
            folder: folder.to_owned(),
            frame_sec,
            frame_count,
        })
    }

    pub fn shoot(&self, commands: &mut EditorCommands) -> Result<()> {
        let newest = Rc::new(Cell::new(None));
        let given = newest.clone();
        let runtime = commands.runtime_mut();
        runtime.start_recording_frames(FrameRecording {
            frame_sec: self.frame_sec,
            view: None,
            sink: Box::new(move |picture| {
                given.set(Some(picture));
                Ok(())
            }),
        })?;
        if let Some(audio) = runtime.world.service_mut::<Audio>() {
            audio.engine.start_recording();
        }
        let metadata = self.write_frames(commands, &newest)?;
        let runtime = commands.runtime_mut();
        runtime.stop_recording_frames();
        let audio = runtime.world.service_mut::<Audio>();
        let sound = audio.map_or_else(Vec::new, |audio| audio.engine.take_recording());
        self.write_sound(sound)?;
        write_file_atomic(
            &self.folder.join("movie.json"),
            metadata.to_canonical_text().as_bytes(),
        )?;
        let folder = path_text(&self.folder);
        info!(
            "Wrote {} frames to '{folder}' (MP4: python scripts/capture/encode_movie.py {folder})",
            self.frame_count
        );
        Ok(())
    }

    /// Returns what `movie.json` tells.
    fn write_frames(
        &self,
        commands: &mut EditorCommands,
        newest: &Cell<Option<Picture>>,
    ) -> Result<Json> {
        let mut movie = Json::Null;
        for frame in 0..self.frame_count {
            let end = commands
                .step_frame()
                .context(format_args!("frame {frame} of {}", self.frame_count))?;
            if end == FrameEnd::Quit {
                bail!("the game quit at frame {frame} of {}", self.frame_count);
            }
            let Some(picture) = newest.take() else {
                bail!("frame {frame} was not drawn");
            };
            let file = self.folder.join(format!("frame_{frame:06}.png"));
            if frame > 0 {
                save_png(&file, &picture, None)?;
                continue;
            }
            let taken = commands.runtime_mut().capture_metadata();
            save_png(&file, &picture, Some(&taken))?;
            movie = json_object! {
                "FrameRate": 1.0 / self.frame_sec,
                "FrameCount": self.frame_count,
                "Width": picture.width,
                "Height": picture.height,
                "FramePattern": "frame_%06d.png",
                "AudioPath": SOUND_FILE,
                "AudioSampleRate": AUDIO_SAMPLE_RATE_HZ,
                "AudioChannels": SOUND_CHANNELS as u64,
                "AudioFrameCount": self.sound_frames() as u64,
                "CaptureMetadata": taken,
            };
        }
        Ok(movie)
    }

    fn sound_frames(&self) -> usize {
        let length_sec = self.frame_count as f64 * self.frame_sec;
        (length_sec * f64::from(AUDIO_SAMPLE_RATE_HZ)).round() as usize
    }

    /// The ticks mix the sound, so it can be one tick longer or shorter than the frames.
    fn write_sound(&self, mut sound: Vec<Frame>) -> Result<()> {
        sound.resize(self.sound_frames(), Frame::default());
        write_wav_pcm16(&self.folder.join(SOUND_FILE), &sound)
    }
}
