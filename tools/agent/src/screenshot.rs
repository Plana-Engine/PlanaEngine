//! What the window shows, saved and copied for a person who pressed the key.

use std::path::PathBuf;

use log::{error, info};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_platform::disk::{local_time_stamp_for_file_name, path_text, write_file_atomic};

use plana_runtime::runtime::Runtime;

use plana_pictures::file::encode_png;

#[derive(Debug)]
pub struct SavedScreenshot {
    pub path: String,
    pub file: PathBuf,
    pub width: u32,
    pub height: u32,
    pub copied_to_clipboard: Result<()>,
}

/// Into the capture folder and the clipboard.
pub fn save_screenshot(runtime: &mut Runtime) -> Result<SavedScreenshot> {
    let picture = runtime
        .draw_picture(false)
        .context("the screenshot was not rendered")?;
    let (width, height) = (picture.width, picture.height);
    let png = encode_png(&picture, Some(&runtime.capture_metadata()))?;
    // Copied first: with a capture folder that cannot be written there is still the picture to paste.
    let copied_to_clipboard =
        runtime
            .platform()
            .copy_image_to_clipboard(width, height, &picture.rgba8, &png);
    let (path, file) = new_screenshot_path(runtime)?;
    write_file_atomic(&file, &png)?;
    Ok(SavedScreenshot {
        path,
        file,
        width,
        height,
        copied_to_clipboard,
    })
}

fn new_screenshot_path(runtime: &Runtime) -> Result<(String, PathBuf)> {
    const MOST_IN_ONE_SECOND: u32 = 99;
    let stamp = local_time_stamp_for_file_name();
    for number in 1..=MOST_IN_ONE_SECOND {
        let path = match number {
            1 => format!("capture/screenshot_{stamp}.png"),
            _ => format!("capture/screenshot_{stamp}_{number}.png"),
        };
        let file = runtime.files().resolve_mounted_write_path(&path);
        let file = file
            .ok_or_else(|| Error::new(ErrorCode::IoFailed, "the capture folder is not writable"))?;
        if !file.exists() {
            return Ok((path, file));
        }
    }
    let message =
        format!("the capture folder already holds {MOST_IN_ONE_SECOND} screenshots of this second");
    Err(Error::new(ErrorCode::IoFailed, message))
}

/// Between two frames of a game with a window. Returns what to tell the person when they pressed the key.
pub fn save_screenshot_on_key_press(runtime: &mut Runtime) -> Option<Result<String>> {
    if !runtime.platform().consume_screenshot_key_press() || !runtime.has_graphics() {
        return None;
    }
    let told = save_screenshot(runtime).map(|saved| {
        let copied = match &saved.copied_to_clipboard {
            Ok(()) => "copied to clipboard".to_owned(),
            Err(error) => format!("clipboard copy failed: {}", error.message),
        };
        let SavedScreenshot {
            path,
            width,
            height,
            ..
        } = &saved;
        let text = format!("Saved {path} ({width}x{height}), {copied}");
        info!("{text} -> {}", path_text(&saved.file));
        text
    });
    if let Err(error) = &told {
        error!("Screenshot: {}", error.message);
    }
    Some(told)
}
