//! `--write-movie`: every frame as a picture, with the sound of the game, each frame the same length however long it
//! takes to draw.

use std::cell::Cell;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use log::info;
use plana_agent::EditorCommands;
use plana_agent::film_folder::FilmFolder;
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_platform::disk::path_text;
use plana_render::Picture;
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::{FrameEnd, FrameRecording};
use plana_runtime::sounds::Audio;

const DEFAULT_LENGTH_SEC: f64 = 15.0;

pub struct Film {
    path: PathBuf,
    folder: FilmFolder,
    frame_count: u64,
}

impl Film {
    pub fn new(path: &Path, frames: Option<u64>, config: &RuntimeConfig) -> Result<Self> {
        let frame_sec = config
            .fixed_frame_sec()
            .unwrap_or_else(|| 1.0 / f64::from(config.tick_hz));
        let usual = (DEFAULT_LENGTH_SEC / frame_sec).round() as u64;
        let frame_count = frames.unwrap_or(usual);
        if frame_count == 0 {
            bail!("--write-movie needs --frames of 1 or more");
        }
        Ok(Self {
            path: path.to_owned(),
            folder: FilmFolder::create(path, frame_sec).context("--write-movie")?,
            frame_count,
        })
    }

    pub fn shoot(mut self, commands: &mut EditorCommands) -> Result<()> {
        let newest = Rc::new(Cell::new(None));
        let given = newest.clone();
        let runtime = commands.runtime_mut();
        runtime.start_recording_frames(FrameRecording {
            frame_sec: self.folder.frame_sec(),
            view: None,
            sink: Box::new(move |picture| {
                given.set(Some(picture));
                Ok(())
            }),
        })?;
        if let Some(audio) = runtime.world.service_mut::<Audio>() {
            audio.engine.start_recording();
        }
        self.write_frames(commands, &newest)?;
        let runtime = commands.runtime_mut();
        runtime.stop_recording_frames();
        let audio = runtime.world.service_mut::<Audio>();
        let sound = audio.map_or_else(Vec::new, |audio| audio.engine.take_recording());
        self.folder.finish(sound)?;
        let folder = path_text(&self.path);
        info!(
            "Wrote {} frames to '{folder}' (MP4: python scripts/capture/encode_movie.py {folder})",
            self.frame_count
        );
        Ok(())
    }

    fn write_frames(
        &mut self,
        commands: &mut EditorCommands,
        newest: &Cell<Option<Picture>>,
    ) -> Result<()> {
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
            self.folder
                .add(&picture, || commands.runtime_mut().capture_metadata())?;
        }
        Ok(())
    }
}
