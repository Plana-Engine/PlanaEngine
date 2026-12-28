//! Stills of a video from any program: Windows decodes them itself, and elsewhere the program ffmpeg does.

#[cfg(not(windows))]
mod ffmpeg;
#[cfg(windows)]
mod windows_media;

#[cfg(not(windows))]
pub use ffmpeg::Video;
#[cfg(windows)]
pub use windows_media::Video;
