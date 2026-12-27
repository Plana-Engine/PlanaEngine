//! The modal dialog over the Editor.

use plana_core::string_id::StringId;
use plana_core::ui_control::{UiControlValue, UiTextEdit};
use plana_platform::input::{InputFrame, KeyCode};
use plana_ui::resources::UiRequestedAction;

use crate::context::EditorContext;
use crate::dialogs::{Dialog, DialogState, EditorDialog, Next};
use crate::panel::{Panel, PanelAction};
use crate::shortcuts::KeyChord;
use crate::thumbnails::Thumbnails;

const FIELD: &str = "dialog_field";
const FIELD_ACTION: &str = "editor.dialog_field";

struct OpenDialog {
    dialog: Box<dyn Dialog>,
    state: DialogState,
}

impl OpenDialog {
    fn describe(&mut self, cx: &EditorContext) -> EditorDialog {
        let mut view = EditorDialog {
            shown: true,
            show_confirm: true,
            ..EditorDialog::default()
        };
        if let Some(choices) = &mut self.state.choices {
            choices.search(&self.state.text);
            choices.show(&mut view);
            view.show_field = true;
            view.hint = StringId::new("editor.dialog.search_hint");
            view.confirm_disabled = !choices.has_matches();
        }
        self.dialog.show(cx, &self.state, &mut view);
        if let Some(error) = &self.state.error {
            view.add_styled_line(error, "editor_error");
        }
        view
    }
}

/// Twice the size that a tile shows them at, to be sharp on a fine display.
const PICTURE_PIXELS: (u32, u32) = (416, 234);

pub struct DialogPanel {
    open: Option<OpenDialog>,
    pictures: Thumbnails,
}

impl Default for DialogPanel {
    fn default() -> Self {
        Self {
            open: None,
            pictures: Thumbnails::new(PICTURE_PIXELS),
        }
    }
}

impl DialogPanel {
    pub fn is_open(&self) -> bool {
        self.open.is_some()
    }

    /// `error` says why the last try of the same dialog failed.
    pub(crate) fn open(
        &mut self,
        cx: &mut EditorContext,
        dialog: Box<dyn Dialog>,
        error: Option<String>,
    ) {
        // The panels take no pointer and no text while only the 3D Viewport shows.
        cx.set_immersive(false);
        // The field behind the dialog keeps what was typed and gets none of the keys for the dialog.
        cx.finish_typing();
        let mut open = OpenDialog {
            dialog,
            state: DialogState::default(),
        };
        open.dialog.start(cx, &mut open.state);
        open.state.error = error;
        if let Some(choices) = &open.state.choices {
            let files = cx.commands.runtime().files();
            self.pictures.set_sources(files, choices.pictures());
        }
        let mut view = open.describe(cx);
        self.show_pictures(cx, &open, &mut view);
        if view.show_field {
            cx.shell.edit_text(FIELD, Some(open.state.text.clone()));
        }
        // It shows from this frame on: a hidden field would lose the typing.
        *cx.shell.view() = view;
        self.open = Some(open);
    }

    fn show_pictures(
        &mut self,
        cx: &mut EditorContext,
        open: &OpenDialog,
        view: &mut EditorDialog,
    ) {
        let Some(choices) = &open.state.choices else {
            return;
        };
        let in_view = choices.pictures_in_view(cx.shell);
        self.pictures
            .update(cx, in_view.iter().map(String::as_str), true);
        let runtime = cx.commands.runtime();
        choices.show_pictures(view, |name| self.pictures.show(runtime, cx.shell, name));
    }

    fn try_confirm(&mut self, cx: &mut EditorContext) {
        let Some(mut open) = self.open.take() else {
            return;
        };
        let view = open.describe(cx);
        let can_confirm = view.show_confirm && !view.confirm_disabled;
        if !can_confirm || open.dialog.confirm(cx, &mut open.state) == Next::Stay {
            if can_confirm && view.show_field {
                cx.shell.edit_text(FIELD, Some(open.state.text.clone()));
            }
            self.open = Some(open);
        }
    }
    /// The key that saves the scene answers the question where, or whether, to save it.
    pub(crate) fn confirm_saving(&mut self, cx: &mut EditorContext) {
        let is_about_saving = |open: &OpenDialog| open.dialog.is_about_saving();
        if self.open.as_ref().is_some_and(is_about_saving) {
            self.try_confirm(cx);
        }
    }
    fn try_cancel(&mut self, cx: &mut EditorContext) {
        if let Some(mut open) = self.open.take() {
            if open.describe(cx).show_cancel {
                open.dialog.cancel(cx);
            } else {
                self.open = Some(open);
            }
        }
    }
    fn discard(&mut self, cx: &mut EditorContext, _asked: &UiRequestedAction) {
        if let Some(mut open) = self.open.take() {
            open.dialog.discard(cx);
        }
    }
    fn type_text(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        let Some(open) = &mut self.open else {
            return;
        };
        if open.state.text != asked.text {
            open.state.text.clone_from(&asked.text);
            open.state.error = None;
            if let Some(choices) = &mut open.state.choices {
                choices.pick_first();
            }
        }
        if asked.value == UiControlValue::TextEdit(UiTextEdit::Submitted) {
            self.try_confirm(cx);
        }
    }
    fn click_choice(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        let choices = self
            .open
            .as_mut()
            .and_then(|open| open.state.choices.as_mut());
        let runs = choices
            .zip(asked.item())
            .is_some_and(|(choices, row)| choices.click(row, cx.desk.now_sec));
        if runs {
            self.try_confirm(cx);
        }
    }

    /// While it is open it takes the keys: Escape cancels it, and Enter confirms it unless a field is typed in, which
    /// asks for the same itself.
    pub(crate) fn take_keys(&mut self, cx: &mut EditorContext, input: &InputFrame, delta_sec: f64) {
        let is_typing = cx.shell.typed_field().is_some();
        if KeyChord::new(KeyCode::Escape).was_pressed(input) {
            cx.later(|cx, panels| panels.dialog.try_cancel(cx));
        } else if !is_typing && KeyChord::new(KeyCode::Enter).was_pressed(input) {
            cx.later(|cx, panels| panels.dialog.try_confirm(cx));
        }
        if let Some(OpenDialog { state, .. }) = &mut self.open
            && let Some(choices) = &mut state.choices
        {
            choices.move_pick(input, delta_sec, !state.text.is_empty());
        }
    }
}

impl Panel for DialogPanel {
    const SCREEN: &'static str = "engine://editor/ui/panels/dialog.ui.json";
    const PARENT: &'static str = "root";
    type View = EditorDialog;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.dialog_confirm", |panel, cx, _| {
            panel.try_confirm(cx);
        }),
        ("editor.dialog_cancel", |panel, cx, _| panel.try_cancel(cx)),
        ("editor.dialog_discard", Self::discard),
        (FIELD_ACTION, Self::type_text),
        ("editor.dialog_choice", Self::click_choice),
    ];

    fn update(&mut self, cx: &mut EditorContext) {
        if let Some(open) = &mut self.open
            && open.dialog.update(cx, &mut open.state) == Next::Close
        {
            self.open = None;
        }
        let mut view = EditorDialog::default();
        if let Some(mut open) = self.open.take() {
            view = open.describe(cx);
            self.show_pictures(cx, &open, &mut view);
            self.open = Some(open);
        }
        *cx.shell.view() = view;
        let choices = self
            .open
            .as_mut()
            .and_then(|open| open.state.choices.as_mut());
        if let Some(choices) = choices {
            choices.reveal_picked(cx.shell);
        }
    }
}
