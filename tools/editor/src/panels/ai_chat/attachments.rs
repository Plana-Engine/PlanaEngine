//! The files that go to the agent with the next message.

use std::path::{Path, PathBuf};

use log::warn;
use plana_core::error::Result;
use plana_core::names::file_name;
use plana_pictures::file::save_png;
use plana_platform::disk::{path_text, write_file_atomic};
use plana_platform::platform::{ClipboardImage, FileAsker};
use plana_render::Picture;
use plana_ui::resources::UiRequestedAction;
use plana_world::Reflect;

use super::{AiChat, EditorChat, PAGE};
use crate::context::EditorContext;

/// A file that goes with the next message
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorChatFile {
    pub name: String,
}

pub(super) fn name_of(file: &Path) -> String {
    file_name(&path_text(file)).to_owned()
}

pub(super) fn pick_files(cx: &mut EditorContext) {
    let filter = cx.text("editor.chat.any_file");
    let window = cx.runtime_mut().platform();
    if !window.show_open_file_dialog(FileAsker::AiChat, &filter, "*") {
        cx.say("editor.status.attach_needs_window");
    }
}

impl AiChat {
    pub(super) fn attach(&mut self, files: impl IntoIterator<Item = impl Into<PathBuf>>) {
        for file in files {
            let file = file.into();
            if !self.attached.contains(&file) {
                self.attached.push(file);
            }
        }
    }
    pub(super) fn detach(&mut self, _: &mut EditorContext, asked: &UiRequestedAction) {
        if let Some(place) = asked.item().filter(|&place| place < self.attached.len()) {
            self.attached.remove(place);
        }
    }

    /// Takes those that were picked or dropped on the page.
    pub(super) fn take_given_files(&mut self, cx: &mut EditorContext) {
        let is_pointed_at = cx.shell.is_pointer_on(PAGE);
        let window = cx.runtime_mut().platform();
        let mut files = window.take_picked_files(FileAsker::AiChat);
        if is_pointed_at {
            files.append(&mut window.take_opened_files());
        }
        self.focuses_input |= !files.is_empty();
        self.attach(files);
    }
    pub(super) fn paste_files(&mut self, cx: &mut EditorContext) {
        let window = cx.runtime_mut().platform();
        let files = window.clipboard_files();
        if !files.is_empty() {
            self.attach(files);
        } else if let Some(image) = window.clipboard_image() {
            match self.keep_pasted(image) {
                Ok(file) => self.attach(file),
                Err(error) => cx.show_error(error.message),
            }
        }
    }

    /// The agent gets files, so a picture that is none becomes one.
    fn keep_pasted(&self, image: ClipboardImage) -> Result<Option<PathBuf>> {
        let Some(place) = &self.place else {
            return Ok(None);
        };
        let folder = place.folder.pasted_folder();
        let mut files = (1_u32..).map(|number| folder.join(format!("pasted_{number}.png")));
        let Some(file) = files.find(|file| !file.exists()) else {
            return Ok(None);
        };
        match image {
            ClipboardImage::Png(bytes) => write_file_atomic(&file, &bytes)?,
            ClipboardImage::Pixels {
                width,
                height,
                rgba8,
            } => {
                let picture = Picture {
                    width,
                    height,
                    rgba8,
                };
                save_png(&file, &picture, None)?;
            }
        }
        Ok(Some(file))
    }
    /// Those of a conversation that ended. One that waits for the next message stays.
    pub(super) fn delete_pasted(&self) {
        let Some(place) = &self.place else {
            return;
        };
        let folder = std::fs::read_dir(place.folder.pasted_folder());
        for entry in folder.into_iter().flatten().flatten() {
            let file = entry.path();
            if !self.attached.contains(&file)
                && let Err(error) = std::fs::remove_file(&file)
            {
                warn!("'{}' was not deleted: {error}", path_text(&file));
            }
        }
    }

    pub(super) fn show_attached(&self, cx: &mut EditorContext) {
        let files = self.attached.iter().map(|file| EditorChatFile {
            name: name_of(file),
        });
        cx.shell.view::<EditorChat>().files = files.collect();
    }
}
