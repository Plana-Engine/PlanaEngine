//! Looking at a video as pictures.

use std::path::Path;

use base64::Engine as _;
use base64::engine::general_purpose::STANDARD;
use plana_core::error::{Error, Result, ResultContext as _};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;
use plana_pictures::file::encode_png;
use plana_platform::disk::path_text;

use super::paths::find_readable_file;
use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::image_sheet::StillSheet;
use crate::video_reader::Video;

/// Agents shrink larger pictures.
const MAX_SHEET_PIXELS: u32 = 1920;

pub fn commands() -> Vec<EditorCommand> {
    vec![EditorCommand::query(
        "video_read",
        "See a video file, one that a person attached or a recording: one picture with stills spread evenly over the \
         time from from_sec to to_sec, row by row, and the second of each. Look at the whole video first, then at the \
         part that matters: a shorter time shows motion, fewer stills are larger (still_count=1 is the full picture). \
         The sound is not read",
        read,
    )]
}

#[derive(Clone, Debug, Reflect)]
struct Read {
    /// An absolute path or a logical one such as 'capture/<name>.mp4'
    #[field(required)]
    path: String,
    #[field(at_least = 0.0)]
    from_sec: f64,
    /// Default: the end of the video
    #[field(at_least = 0.0)]
    to_sec: Option<f64>,
    #[field(default = 16, at_least = 1, at_most = 16)]
    still_count: u32,
}

fn read(commands: &EditorCommands, params: Read) -> Result<Json> {
    let given = Path::new(&params.path);
    let file = if given.is_absolute() && given.is_file() {
        given.to_owned()
    } else {
        find_readable_file(commands.runtime(), &params.path)?
    };
    // The media objects of Windows are waited for, which a thread with windows must not do.
    std::thread::scope(|scope| {
        let reading = scope.spawn(|| read_stills(&file, &params));
        reading.join().expect("reading a video does not panic")
    })
    .context(path_text(&file))
}

fn read_stills(file: &Path, params: &Read) -> Result<Json> {
    let video = Video::open(file)?;
    let duration_sec = video.duration_sec;
    let to_sec = params.to_sec.unwrap_or(duration_sec).min(duration_sec);
    let from_sec = params.from_sec;
    if from_sec >= to_sec {
        return Err(Error::invalid(format!(
            "from_sec {from_sec} is not before to_sec {to_sec}; the video is {duration_sec} s long"
        )));
    }

    let (columns, rows) = StillSheet::grid(params.still_count);
    let largest = (MAX_SHEET_PIXELS / columns, MAX_SHEET_PIXELS / rows);
    let mut sheet = StillSheet::new(params.still_count, largest.0);
    for still in 0..params.still_count {
        // The middle of each of the equal parts of the time.
        let share = (f64::from(still) + 0.5) / f64::from(params.still_count);
        let at_sec = from_sec + (to_sec - from_sec) * share;
        let Some(picture) = video.read_still(at_sec, largest)? else {
            break;
        };
        sheet.draw(&picture, at_sec);
    }
    if sheet.stills.is_empty() {
        return Err(Error::invalid(format!(
            "there is no picture between {from_sec} and {to_sec} s"
        )));
    }
    sheet.cut_empty_rows();
    Ok(json_object! {
        "duration_sec": duration_sec,
        "cell_width": sheet.cell.0,
        "cell_height": sheet.cell.1,
        "stills": sheet.stills,
        "png_base64": STANDARD.encode(encode_png(&sheet.picture, None)?),
    })
}
