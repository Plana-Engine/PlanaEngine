//! Films a few seconds of what the game shows and sounds like: stills on one sheet, the sound in numbers and, with
//! ffmpeg, a video.

use std::cell::Cell;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use log::{info, warn};
use plana_audio::{Frame, SoundSummary};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::{AUDIO_SAMPLE_RATE_HZ, json_object};
use plana_platform::disk::path_text;
use plana_platform::process::find_executable_on_path;
use plana_render::Picture;
use plana_runtime::runtime::{FrameRecording, Runtime};
use plana_runtime::sounds::Audio;
use plana_world::components::Transform;
use plana_world::debug_draw::DebugDrawParams;

use crate::EditorCommands;
use crate::capture_metadata::append_mp4_metadata;
use crate::commands::paths::find_writable_capture_png;
use crate::image_sheet::{PixelRect, draw_part, filled_picture};
use crate::recording::RecordingMetadata;
use crate::video_writer::VideoWriter;
use crate::world_editor::refused;
use plana_pictures::file::save_png;

const MAX_CELL_WIDTH: u32 = 480;
const MAX_COLUMNS: u32 = 4;

#[derive(Clone, Debug)]
pub struct RecordingOptions {
    pub frames_per_sec: u32,
    pub frame_count: u32,
    /// Spread evenly over the frames; no more than those.
    pub still_count: u32,
    /// Runs the simulation meanwhile and pauses it again after; otherwise it stays as it is, playing or paused.
    pub plays_simulation: bool,
    /// Looks from here instead of from the camera of the game.
    pub view: Option<Transform>,
}

impl Default for RecordingOptions {
    fn default() -> Self {
        Self {
            frames_per_sec: 30,
            frame_count: 90,
            still_count: 8,
            plays_simulation: true,
            view: None,
        }
    }
}

/// The one recording at a time that `EditorCommands` makes with the frames it runs.
#[derive(Default)]
pub(crate) struct Recorder {
    state: State,
}

#[derive(Default)]
enum State {
    #[default]
    Idle,
    Filming(Box<Film>),
    /// ffmpeg works on the video.
    Writing(Box<Writing>),
    Ended(Result<Json>),
}

struct Film {
    options: RecordingOptions,
    sheet_file: PathBuf,
    video: Option<Video>,
    /// Where the runtime leaves the picture of each frame.
    newest: Rc<Cell<Option<Picture>>>,
    frames: u32,
    sheet: Sheet,
    metadata: RecordingMetadata,
    was_paused: bool,
    showed_cameras: bool,
}

struct Video {
    file: PathBuf,
    ffmpeg: PathBuf,
    /// From the first picture on, whose size the video has.
    writer: Option<VideoWriter>,
}

struct Writing {
    writer: VideoWriter,
    file: PathBuf,
    metadata: Json,
    report: Json,
}

struct Sheet {
    picture: Picture,
    columns: u32,
    cell: (u32, u32),
    stills: Vec<Json>,
}

impl Sheet {
    fn new(still_count: u32) -> Self {
        Self {
            picture: filled_picture(0, 0, 0),
            columns: f64::from(still_count).sqrt().ceil().min(MAX_COLUMNS.into()) as u32,
            cell: (0, 0),
            stills: Vec::new(),
        }
    }

    fn draw(&mut self, picture: &Picture, still_count: u32, at_sec: f64) {
        let index = self.stills.len() as u32;
        if index == 0 {
            let width = picture.width.min(MAX_CELL_WIDTH);
            self.cell = (width, (width * picture.height / picture.width).max(1));
            let rows = still_count.div_ceil(self.columns);
            self.picture = filled_picture(width * self.columns, self.cell.1 * rows, 0);
        }
        let (width, height) = self.cell;
        let (column, row) = (index % self.columns, index / self.columns);
        let from = PixelRect {
            width: picture.width,
            height: picture.height,
            ..PixelRect::default()
        };
        let to = PixelRect {
            x: column * width,
            y: row * height,
            width,
            height,
        };
        draw_part(picture, from, &mut self.picture, to);
        self.stills.push(json_object! {
            "at_sec": at_sec,
            "column": column,
            "row": row,
        });
    }

    /// A recording that ends early leaves rows empty.
    fn cut_empty_rows(&mut self) {
        let rows = (self.stills.len() as u32).div_ceil(self.columns);
        self.picture.height = rows * self.cell.1;
        let bytes = self.picture.width as usize * self.picture.height as usize * 4;
        self.picture.rgba8.truncate(bytes);
    }
}

impl Film {
    fn seconds(&self) -> f64 {
        f64::from(self.frames) / f64::from(self.options.frames_per_sec)
    }

    /// Still n of N closes the n-th of N equal parts of the time, so the last one is the last frame.
    fn is_still_due(&self) -> bool {
        let RecordingOptions {
            frame_count,
            still_count,
            ..
        } = self.options;
        let still = self.sheet.stills.len() as u32;
        still < still_count && self.frames + 1 >= (still + 1) * frame_count / still_count
    }

    fn add_to_video(&mut self, picture: &Picture) -> Result<()> {
        let Some(video) = &mut self.video else {
            return Ok(());
        };
        let writer = match &mut video.writer {
            Some(writer) => writer,
            none => none.insert(VideoWriter::start(
                &video.ffmpeg,
                &video.file,
                (picture.width, picture.height),
                self.options.frames_per_sec,
            )?),
        };
        if let Err(error) = writer.add(picture) {
            // ffmpeg is gone, and in its last words it told why.
            while !writer.poll()? {
                std::thread::yield_now();
            }
            return Err(error);
        }
        Ok(())
    }

    /// Gives the runtime back as it was, and returns the sound of the film.
    fn stop(&self, runtime: &mut Runtime) -> Vec<Frame> {
        runtime.stop_recording_frames();
        // A person who pauses or stops meanwhile has the last word.
        if self.options.plays_simulation && self.was_paused && !runtime.is_paused() {
            runtime.set_paused(true);
        }
        show_cameras(runtime, self.showed_cameras);
        let audio = runtime.world.service_mut::<Audio>();
        let mut sound = audio.map_or_else(Vec::new, |audio| audio.engine.take_recording());
        // The ticks mix the sound, so it can be one tick longer or shorter than the frames.
        let sound_frames = self.seconds() * f64::from(AUDIO_SAMPLE_RATE_HZ);
        sound.resize(sound_frames.round() as usize, Frame::default());
        sound
    }

    /// After the last frame.
    fn finish(mut self, runtime: &mut Runtime) -> Result<State> {
        let sound = self.stop(runtime);
        let duration_sec = self.seconds();
        let metadata = self.metadata.build(runtime);
        self.sheet.cut_empty_rows();
        save_png(&self.sheet_file, &self.sheet.picture, Some(&metadata))?;
        let report = json_object! {
            "sheet_path": path_text(&self.sheet_file),
            "duration_sec": duration_sec,
            "frames": self.frames,
            "cell_width": self.sheet.cell.0,
            "cell_height": self.sheet.cell.1,
            "stills": self.sheet.stills,
            "sound": SoundSummary::of(&sound).to_json(),
        };
        let Some(video) = self.video else {
            return Ok(State::Ended(Ok(report)));
        };
        let mut writer = video.writer.expect("every frame was added to the video");
        writer.finish(&sound)?;
        Ok(State::Writing(Box::new(Writing {
            writer,
            file: video.file,
            metadata,
            report,
        })))
    }
}

impl Writing {
    /// `None` while ffmpeg works.
    fn poll(&mut self) -> Result<Option<Json>> {
        if !self.writer.poll()? {
            return Ok(None);
        }
        append_mp4_metadata(&self.file, &self.metadata)?;
        let mut report = std::mem::take(&mut self.report);
        report.set("video_path", path_text(&self.file));
        Ok(Some(report))
    }
}

/// The markers that stand where cameras are. Returns whether they were shown.
pub(crate) fn show_cameras(runtime: &mut Runtime, shown: bool) -> bool {
    let params = runtime.world.resource_mut::<DebugDrawParams>();
    params.is_some_and(|params| std::mem::replace(&mut params.cameras, shown))
}

fn stopped_early() -> Error {
    let message = "the recording was stopped before its end";
    Error::new(ErrorCode::Cancelled, message)
}

/// The Editor starts and ends a recording while its frames go on; `render_record` runs the frames itself.
impl EditorCommands {
    /// `path` is a PNG of the capture folder for the sheet of stills alone, or an .mp4 for a video beside it.
    pub fn start_recording(&mut self, path: &str, options: RecordingOptions) -> Result<()> {
        let asked = Path::new(path);
        let is_video = asked
            .extension()
            .is_some_and(|extension| extension.eq_ignore_ascii_case("mp4"));
        let sheet = if is_video {
            asked.with_extension("png")
        } else {
            asked.to_owned()
        };
        let sheet_file = find_writable_capture_png(self.runtime(), &path_text(&sheet))
            .context("Path (.png or .mp4)")?;
        if self.is_recording() {
            return Err(refused(
                "a recording is still running; wait until it is done",
            ));
        }
        let video = is_video.then(|| find_video(&sheet_file)).transpose()?;

        let newest = Rc::new(Cell::new(None));
        let given = newest.clone();
        self.runtime_mut().start_recording_frames(FrameRecording {
            frame_sec: 1.0 / f64::from(options.frames_per_sec),
            view: options.view.clone(),
            sink: Box::new(move |picture| {
                given.set(Some(picture));
                Ok(())
            }),
        })?;
        let metadata = RecordingMetadata::new(self, options.frames_per_sec);
        let runtime = self.runtime_mut();
        let was_paused = runtime.is_paused();
        if options.plays_simulation {
            runtime.set_paused(false);
        }
        if let Some(audio) = runtime.world.service_mut::<Audio>() {
            audio.engine.start_recording();
        }
        let showed_cameras = show_cameras(runtime, false);
        if runtime.find_open_effect().is_some() {
            runtime.restart_effects();
        }
        self.recorder.state = State::Filming(Box::new(Film {
            sheet: Sheet::new(options.still_count),
            options,
            sheet_file,
            video,
            newest,
            frames: 0,
            metadata,
            was_paused,
            showed_cameras,
        }));
        Ok(())
    }

    /// Whether frames are still taken.
    pub fn is_filming(&self) -> bool {
        matches!(self.recorder.state, State::Filming(_))
    }
    /// Also while ffmpeg finishes the video.
    pub fn is_recording(&self) -> bool {
        matches!(self.recorder.state, State::Filming(_) | State::Writing(_))
    }
    /// How much of the film is taken, 0 to 1; `None` when none is being taken.
    pub fn recorded_share(&self) -> Option<f64> {
        let State::Filming(film) = &self.recorder.state else {
            return None;
        };
        Some(f64::from(film.frames) / f64::from(film.options.frame_count))
    }
    /// Of the film that is being taken.
    pub fn recorded_sec(&self) -> f64 {
        match &self.recorder.state {
            State::Filming(film) => film.seconds(),
            _ => 0.0,
        }
    }

    /// The next frame is the last one, and what was filmed is kept.
    pub fn finish_recording(&mut self) {
        if let State::Filming(film) = &mut self.recorder.state {
            let stills = film.sheet.stills.len() as u32;
            film.options.frame_count = film.frames + 1;
            film.options.still_count = film.options.still_count.min(stills + 1);
        }
    }

    /// Nothing of it is kept.
    pub fn cancel_recording(&mut self) {
        match std::mem::take(&mut self.recorder.state) {
            State::Filming(film) => {
                film.stop(self.runtime_mut());
                self.end_recording(Err(stopped_early()));
            }
            State::Writing(_) => self.end_recording(Err(stopped_early())),
            other => self.recorder.state = other,
        }
    }

    /// How the recording ended, once.
    pub fn take_ended_recording(&mut self) -> Option<Result<Json>> {
        if let State::Writing(writing) = &mut self.recorder.state
            && let Some(ended) = writing.poll().transpose()
        {
            if ended.is_err() {
                _ = std::fs::remove_file(&writing.file);
            }
            self.end_recording(ended);
        }
        match std::mem::take(&mut self.recorder.state) {
            State::Ended(ended) => Some(ended),
            other => {
                self.recorder.state = other;
                None
            }
        }
    }

    fn end_recording(&mut self, ended: Result<Json>) {
        match &ended {
            Ok(report) => {
                let file = report.str_or("video_path", report.str_or("sheet_path", ""));
                let frames = report["frames"].as_u64().unwrap_or_default();
                info!("Recorded {frames} frames to '{file}'");
            }
            Err(error) => warn!("Recording failed: {}", error.message),
        }
        self.recorder.state = State::Ended(ended);
    }

    /// After each frame of the runtime.
    pub(crate) fn film_frame(&mut self) {
        let State::Filming(film) = &self.recorder.state else {
            return;
        };
        let Some(picture) = film.newest.take() else {
            return;
        };
        let State::Filming(mut film) = std::mem::take(&mut self.recorder.state) else {
            return;
        };
        let is_last = film.frames + 1 == film.options.frame_count;
        film.metadata.add_frame(self, is_last);
        if film.is_still_due() {
            let still_count = film.options.still_count;
            film.sheet.draw(&picture, still_count, film.seconds());
        }
        if let Err(error) = film.add_to_video(&picture) {
            film.stop(self.runtime_mut());
            self.end_recording(Err(error));
            return;
        }
        film.frames += 1;
        if !is_last {
            self.recorder.state = State::Filming(film);
            return;
        }
        match film.finish(self.runtime_mut()) {
            Ok(State::Ended(ended)) => self.end_recording(ended),
            Ok(next) => self.recorder.state = next,
            Err(error) => self.end_recording(Err(error)),
        }
    }
}

fn find_video(sheet_file: &Path) -> Result<Video> {
    let ffmpeg = find_executable_on_path("ffmpeg").ok_or_else(|| {
        let message = "a video needs ffmpeg, and it is not on PATH; install it, or record to a .png for the stills \
                       alone";
        Error::new(ErrorCode::NotFound, message)
    })?;
    if let Some(folder) = sheet_file.parent() {
        // ffmpeg makes none.
        std::fs::create_dir_all(folder).map_err(|error| {
            let message = format!("'{}' could not be made: {error}", path_text(folder));
            Error::new(ErrorCode::IoFailed, message)
        })?;
    }
    Ok(Video {
        file: sheet_file.with_extension("mp4"),
        ffmpeg,
        writer: None,
    })
}
