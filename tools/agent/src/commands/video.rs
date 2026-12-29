//! Looking at a video as pictures.

use std::path::Path;

use base64::Engine as _;
use base64::engine::general_purpose::STANDARD;
use plana_core::error::{Error, Result, ResultContext as _};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect;
use plana_pictures::file::{decode_png, encode_png};
use plana_platform::disk::path_text;
use plana_runtime::asset_cooking::CookProcess;

use super::paths::find_readable_file;
use crate::EditorCommands;
use crate::asset_import::{pick_cooker, wait_for};
use crate::command::EditorCommand;
use crate::image_sheet::StillSheet;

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
    let (columns, rows) = StillSheet::grid(params.still_count);
    let largest = (MAX_SHEET_PIXELS / columns, MAX_SHEET_PIXELS / rows);
    let mut cooker = CookProcess::list_stills(
        &pick_cooker(commands.runtime())?,
        &file,
        params.still_count,
        (params.from_sec, params.to_sec),
        largest,
    )?;
    let report = wait_for(|| cooker.take_report()).context(path_text(&file))?;

    let mut sheet = StillSheet::new(params.still_count, largest.0);
    for still in report["stills"].elements() {
        let png = STANDARD.decode(still["png_base64"].as_str().unwrap_or_default());
        let png = png.map_err(|error| Error::invalid(format!("a still is not base64: {error}")))?;
        let at_sec = still["at_sec"].as_f64().unwrap_or_default();
        sheet.draw(&decode_png(&png)?, at_sec);
    }
    sheet.cut_empty_rows();
    Ok(json_object! {
        "duration_sec": report["duration_sec"].clone(),
        "cell_width": sheet.cell.0,
        "cell_height": sheet.cell.1,
        "stills": sheet.stills,
        "png_base64": STANDARD.encode(encode_png(&sheet.picture, None)?),
    })
}
