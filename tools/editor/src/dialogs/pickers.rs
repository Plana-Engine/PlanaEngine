use crate::context::{EditorContext, EditorTask};
use crate::dialogs::{ChoiceList, Dialog, DialogChoice, DialogState, EditorDialog, Next};
use plana_core::string_id::StringId;

/// A list to pick one thing from.
pub struct Picker {
    pub title: String,
    /// String key of the button that picks.
    pub confirm: &'static str,
    /// Taken when the dialog opens.
    pub choices: Vec<DialogChoice>,
    /// A button for no choice at all: its string key and what it does.
    pub clear: Option<(&'static str, EditorTask)>,
}

impl Dialog for Picker {
    fn start(&mut self, _cx: &mut EditorContext, state: &mut DialogState) {
        state.choices = Some(ChoiceList::new(std::mem::take(&mut self.choices)));
    }
    fn show(&self, cx: &EditorContext, _state: &DialogState, view: &mut EditorDialog) {
        view.title.clone_from(&self.title);
        view.confirm = cx.text(self.confirm);
        if let Some((label, _)) = &self.clear {
            view.show_discard = true;
            view.discard = StringId::new(label);
        }
    }
    fn confirm(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        state.run_picked(cx)
    }
    fn discard(&mut self, cx: &mut EditorContext) {
        if let Some((_, clear)) = self.clear.take() {
            cx.tasks.push_back(clear);
        }
    }
}
