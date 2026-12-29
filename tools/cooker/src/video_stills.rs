//! Stills of a video from any program: Windows decodes them itself, and elsewhere the program ffmpeg does.
//!
//! The engine asks this program for them because Windows crashes now and then in a program that opens the same video a
//! second time (`SingleClipSource::TryGetCachedSource` of Windows.Media.Editing finds a clip that is being released).

use std::path::Path;

use base64::Engine as _;
use base64::engine::general_purpose::STANDARD;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;

#[cfg(not(windows))]
mod ffmpeg;
#[cfg(windows)]
mod windows_media;

#[cfg(not(windows))]
use ffmpeg::Video;
#[cfg(windows)]
use windows_media::Video;

/// Which stills, spread evenly over the time.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct StillsWanted {
    pub count: u32,
    pub from_sec: f64,
    /// `None`: the end of the video.
    pub to_sec: Option<f64>,
    /// Larger stills are made smaller.
    pub largest: (u32, u32),
}

/// `{"duration_sec": number, "stills": [{"at_sec": number, "png_base64": text}]}`
pub fn read_stills(file: &Path, wanted: &StillsWanted) -> Result<Json> {
    let video = Video::open(file)?;
    let duration_sec = video.duration_sec;
    let to_sec = wanted.to_sec.unwrap_or(duration_sec).min(duration_sec);
    let from_sec = wanted.from_sec;
    if from_sec >= to_sec {
        bail!(
            "from_sec {from_sec} is not before to_sec {to_sec}; the video is {duration_sec} s long"
        );
    }
    let mut stills = Vec::new();
    for still in 0..wanted.count {
        // The middle of each of the equal parts of the time.
        let share = (f64::from(still) + 0.5) / f64::from(wanted.count);
        let at_sec = from_sec + (to_sec - from_sec) * share;
        let Some(png) = video.read_still(at_sec, wanted.largest)? else {
            break;
        };
        stills.push(json_object! { "at_sec": at_sec, "png_base64": STANDARD.encode(png) });
    }
    if stills.is_empty() {
        bail!("there is no picture between {from_sec} and {to_sec} s");
    }
    Ok(json_object! { "duration_sec": duration_sec, "stills": stills })
}
