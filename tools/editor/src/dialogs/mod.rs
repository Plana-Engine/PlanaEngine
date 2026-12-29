//! What each dialog over the Editor says and does. `DialogPanel` shows the one that is open.

mod choices;
mod files;
mod import;
mod pickers;
mod rename;
mod unsaved;

use plana_core::string_id::StringId;
use plana_world::{Reflect, Resource};

use crate::context::EditorContext;
use crate::shell_view::EditorReportItem;

pub use choices::{ChoiceList, DialogChoice, DialogTile};
pub use files::{
    LoadScene, MakePrefab, MakePrefabVariant, NewParticleEffect, PathDefaults, SavePath,
    complete_file_path,
};
pub(crate) use import::{FileImports, pick_files_to_import, take_offered_files};
pub use pickers::Picker;
pub use rename::{Rename, RenameEmitter};
pub use unsaved::{Recover, Unsaved};

/// One tile, or the heading of a group of them, in the modal dialog
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorDialogTile {
    /// The row's screen; empty = a tile
    pub template: String,
    pub name: String,
    pub path: String,
    pub texture: String,
    /// What stands in place of the picture
    pub mark: String,
    #[field(default = StringId::new("editor_card"))]
    pub style: StringId,
}

/// What the modal dialog shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorDialog {
    pub shown: bool,
    pub title: String,
    pub lines: Vec<EditorReportItem>,
    pub show_field: bool,
    /// String key of what the empty field says
    #[field(default = StringId::new("editor.dialog.path_hint"))]
    pub hint: StringId,
    pub show_choices: bool,
    pub choices: Vec<EditorReportItem>,
    pub show_tiles: bool,
    pub tiles: Vec<EditorDialogTile>,
    /// The file of the picked tile
    pub picked_path: String,
    pub show_confirm: bool,
    pub confirm: String,
    pub confirm_disabled: bool,
    pub show_discard: bool,
    /// String key
    #[field(default = StringId::new("editor.dialog.discard"))]
    pub discard: StringId,
    #[field(default = true)]
    pub show_cancel: bool,
    /// String key
    #[field(default = StringId::new("editor.dialog.cancel"))]
    pub cancel: StringId,
}

impl EditorDialog {
    pub fn add_line(&mut self, text: impl Into<String>) {
        self.add_styled_line(text, "editor_body");
    }
    pub fn add_styled_line(&mut self, text: impl Into<String>, style: &str) {
        self.lines.push(EditorReportItem {
            label: text.into(),
            style: StringId::new(style),
            ..EditorReportItem::default()
        });
    }
}

/// Whether the dialog stays open after what a person did in it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Next {
    Close,
    Stay,
}

#[derive(Default)]
pub struct DialogState {
    /// What the text field holds.
    pub text: String,
    /// Why the last try failed.
    pub error: Option<String>,
    pub choices: Option<ChoiceList>,
}

impl DialogState {
    pub(crate) fn fail(&mut self, reason: impl Into<String>) -> Next {
        self.error = Some(reason.into());
        Next::Stay
    }
    /// Runs the picked choice, which may open another dialog.
    pub(crate) fn run_picked(&mut self, cx: &mut EditorContext) -> Next {
        let run = self.choices.as_mut().and_then(ChoiceList::take_picked);
        let Some(run) = run else {
            return Next::Stay;
        };
        cx.tasks.push_back(run);
        Next::Close
    }
}

/// `confirm` runs only while the button for it shows and is not disabled.
pub trait Dialog {
    /// Fills in the text and the choices when it opens.
    fn start(&mut self, _cx: &mut EditorContext, _state: &mut DialogState) {}
    fn show(&self, cx: &EditorContext, state: &DialogState, view: &mut EditorDialog);

    fn confirm(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        state.run_picked(cx)
    }
    /// The button between those that confirm and cancel.
    fn discard(&mut self, _cx: &mut EditorContext) {}
    fn cancel(&mut self, _cx: &mut EditorContext) {}

    /// Whether the button that confirms it saves. Only then Save Scene presses it.
    fn confirm_saves(&self, _cx: &EditorContext) -> bool {
        false
    }
    /// In every frame. It closes when somebody else answered it, or when what it waited for is done.
    fn update(&mut self, _cx: &mut EditorContext, _state: &mut DialogState) -> Next {
        Next::Stay
    }
}
