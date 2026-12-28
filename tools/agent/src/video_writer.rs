//! Videos, written by the program ffmpeg.

use std::path::{Path, PathBuf};
use std::process::Command;

use plana_audio::{Frame, encode_wav_pcm16};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_platform::disk::write_file_atomic;
use plana_platform::process::ChildProcess;
use plana_render::Picture;

use crate::image_sheet::{PixelRect, draw_part, filled_picture};

/// Deleted when this is dropped.
struct TemporaryFile(PathBuf);

impl TemporaryFile {
    fn beside(video: &Path, ending: &str) -> Self {
        let mut path = video.as_os_str().to_owned();
        path.push(ending);
        Self(path.into())
    }
}

impl Drop for TemporaryFile {
    fn drop(&mut self) {
        _ = std::fs::remove_file(&self.0);
    }
}

/// Takes the pictures as they come and the sound at the end. The whole sound is known only after the last picture, so
/// a second run of ffmpeg joins the two.
pub struct VideoWriter {
    ffmpeg: PathBuf,
    video: PathBuf,
    size: (u32, u32),
    run: ChildProcess,
    errors: Vec<String>,
    is_joining: bool,
    pictures: TemporaryFile,
    sound: TemporaryFile,
}

impl VideoWriter {
    pub fn start(
        ffmpeg: &Path,
        video: &Path,
        size: (u32, u32),
        frames_per_sec: u32,
    ) -> Result<Self> {
        let pictures = TemporaryFile::beside(video, ".picture.mp4");
        let (width, height) = size;
        let mut command = Command::new(ffmpeg);
        command
            .args(["-nostdin", "-v", "error", "-y"])
            .args(["-f", "rawvideo", "-pixel_format", "rgba"])
            .args(["-video_size", &format!("{width}x{height}")])
            .args(["-framerate", &frames_per_sec.to_string()])
            .args(["-i", "pipe:0"])
            // H.264 in 4:2:0 plays everywhere, but takes even sizes only.
            .args(["-vf", "crop=trunc(iw/2)*2:trunc(ih/2)*2"])
            .args(["-c:v", "libx264", "-preset", "veryfast", "-crf", "18"])
            .args(["-pix_fmt", "yuv420p", "-movflags", "+faststart"])
            .arg(&pictures.0);
        Ok(Self {
            ffmpeg: ffmpeg.to_owned(),
            video: video.to_owned(),
            size,
            run: start_ffmpeg(command)?,
            errors: Vec::new(),
            is_joining: false,
            pictures,
            sound: TemporaryFile::beside(video, ".sound.wav"),
        })
    }

    /// A picture of another size is stretched to that of the video. After an error `poll` tells what went wrong.
    pub fn add(&mut self, picture: &Picture) -> Result<()> {
        let (width, height) = self.size;
        if (picture.width, picture.height) == self.size {
            return self.run.write(&picture.rgba8);
        }
        let whole = |width, height| PixelRect {
            width,
            height,
            ..PixelRect::default()
        };
        let mut resized = filled_picture(width, height, 0);
        let from = whole(picture.width, picture.height);
        draw_part(picture, from, &mut resized, whole(width, height));
        self.run.write(&resized.rgba8)
    }

    /// After the last picture. The video is there when `poll` says so.
    pub fn finish(&mut self, sound: &[Frame]) -> Result<()> {
        self.run.close_input();
        write_file_atomic(&self.sound.0, &encode_wav_pcm16(sound)?)
    }

    /// Whether the video is complete.
    pub fn poll(&mut self) -> Result<bool> {
        self.run.take_output_lines();
        self.errors.extend(self.run.take_error_lines());
        let Some(exit_code) = self.run.exit_code() else {
            return Ok(false);
        };
        self.errors.extend(self.run.take_error_lines());
        if exit_code != 0 {
            let reason = self.errors.last().map_or("no message", String::as_str);
            let message = format!("ffmpeg could not write the video: {reason}");
            return Err(Error::new(ErrorCode::IoFailed, message));
        }
        if self.is_joining {
            return Ok(true);
        }
        self.join_sound()?;
        Ok(false)
    }

    fn join_sound(&mut self) -> Result<()> {
        let mut command = Command::new(&self.ffmpeg);
        command
            .args(["-nostdin", "-v", "error", "-y", "-i"])
            .arg(&self.pictures.0)
            .arg("-i")
            .arg(&self.sound.0)
            .args(["-map", "0:v", "-map", "1:a", "-c:v", "copy"])
            .args(["-c:a", "aac", "-b:a", "192k", "-movflags", "+faststart"])
            .arg(&self.video);
        self.run = start_ffmpeg(command)?;
        self.run.close_input();
        self.is_joining = true;
        Ok(())
    }
}

fn start_ffmpeg(command: Command) -> Result<ChildProcess> {
    ChildProcess::start(command).context("ffmpeg did not start")
}
