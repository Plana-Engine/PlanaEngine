//! The files that go to the agent with a message: each by its path, and a picture also as what it shows.

use std::fs::{metadata, read};
use std::path::{Path, PathBuf};

use base64::Engine as _;
use base64::prelude::BASE64_STANDARD;
use imagesize::{ImageType, blob_size, image_type};
use log::warn;
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::disk::path_text;

const ATTACHED_LINE: &str = "[Plana Editor] attached: ";

/// A larger picture goes by its path alone: the agents shrink one that they open themselves, but a conversation in which
/// they got a too large one fails from then on.
const MOST_PICTURE_BYTES: u64 = 3_750_000;
const MOST_PICTURE_SIDE: usize = 2000;

/// What a person sends.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct PersonMessage {
    pub text: String,
    pub files: Vec<PathBuf>,
}

impl From<&str> for PersonMessage {
    fn from(text: &str) -> Self {
        text.to_owned().into()
    }
}
impl From<String> for PersonMessage {
    fn from(text: String) -> Self {
        let files = Vec::new();
        Self { text, files }
    }
}

/// The parts of a prompt that follow its text.
pub(super) fn describe_files(files: &[PathBuf], takes_pictures: bool) -> Vec<Json> {
    let mut parts = Vec::new();
    for file in files {
        // Some agents join the texts of a message without anything between them.
        let line = format!("\n{ATTACHED_LINE}{}\n", path_text(file));
        parts.push(json_object! {"type": "text", "text": line});
        if takes_pictures {
            parts.extend(read_picture(file));
        }
    }
    parts
}

/// `None` for what is no picture that every agent takes.
fn read_picture(file: &Path) -> Option<Json> {
    let is_small =
        metadata(file).is_ok_and(|file| file.is_file() && file.len() <= MOST_PICTURE_BYTES);
    if !is_small {
        return None;
    }
    let bytes = read(file)
        .inspect_err(|error| {
            warn!(
                "'{}' is attached by its path alone: {error}",
                path_text(file)
            );
        })
        .ok()?;
    let mime_type = match image_type(&bytes).ok()? {
        ImageType::Png => "image/png",
        ImageType::Jpeg => "image/jpeg",
        ImageType::Gif => "image/gif",
        ImageType::Webp => "image/webp",
        _ => return None,
    };
    let size = blob_size(&bytes).ok()?;
    (size.width.max(size.height) <= MOST_PICTURE_SIDE).then(|| {
        json_object! {
            "type": "image", "mimeType": mime_type, "data": BASE64_STANDARD.encode(&bytes),
        }
    })
}

/// Takes the lines of `describe_files` out of a message as the agent got it.
pub(super) fn split_files(message: &str) -> PersonMessage {
    if !message.contains(ATTACHED_LINE) {
        return message.into();
    }
    let mut files = Vec::new();
    let mut text = Vec::new();
    for line in message.lines() {
        match line.strip_prefix(ATTACHED_LINE) {
            Some(file) => files.push(PathBuf::from(file)),
            None => text.push(line),
        }
    }
    let text = text.join("\n").trim_end().to_owned();
    PersonMessage { text, files }
}
