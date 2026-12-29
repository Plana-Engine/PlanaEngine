//! The files that go to the agent with a message: each by its path.

use std::path::PathBuf;

use plana_platform::disk::path_text;

const ATTACHED_LINE: &str = "[Plana Editor] attached: ";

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

/// The lines that follow the text of a message.
pub(super) fn describe_files(files: &[PathBuf]) -> String {
    let lines = files
        .iter()
        .map(|file| format!("\n{ATTACHED_LINE}{}", path_text(file)));
    lines.collect()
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
