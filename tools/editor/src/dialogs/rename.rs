use plana_core::json_object;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;

use crate::context::EditorContext;
use crate::dialogs::{Dialog, DialogState, EditorDialog, Next};
use crate::names::entity_label;

/// What a dialog about one entity calls it.
pub(super) fn describe_target(cx: &EditorContext, target: Uuid) -> String {
    let world = cx.world();
    let target = world.entities().find_by_uuid(target);
    target.map_or_else(
        || cx.text("editor.dialog.target_gone"),
        |entity| entity_label(world, entity),
    )
}

/// Says that the dialog leaves the other selected entities alone.
pub(super) fn show_only_target(cx: &EditorContext, target: Uuid, view: &mut EditorDialog) {
    let count = cx.selection.all().len();
    if count > 1 {
        let values = [
            ("name", describe_target(cx, target).into()),
            ("count", count.into()),
        ];
        view.add_styled_line(
            cx.text_with("editor.dialog.only_one", values),
            "editor_question",
        );
    }
}

pub struct Rename {
    pub target: Uuid,
}

impl Dialog for Rename {
    fn start(&mut self, cx: &mut EditorContext, state: &mut DialogState) {
        let world = cx.world();
        let target = world.entities().find_by_uuid(self.target);
        state.text = target.map_or_else(String::new, |entity| world.name_of(entity).to_owned());
    }
    fn show(&self, cx: &EditorContext, state: &DialogState, view: &mut EditorDialog) {
        let name = [("name", describe_target(cx, self.target).into())];
        view.title = cx.text_with("editor.dialog.rename_entity", name);
        view.hint = StringId::new("editor.field.empty");
        view.add_line(cx.text("editor.dialog.new_name"));
        view.show_field = true;
        show_only_target(cx, self.target, view);
        view.confirm = cx.text("editor.dialog.rename");
        view.confirm_disabled = state.text.trim().is_empty();
    }
    fn confirm(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        let params = json_object! { "Uuid": self.target.to_string(), "Name": state.text.as_str() };
        match cx.invoke("entity_patch", &params) {
            Ok(_) => Next::Close,
            Err(error) => state.fail(error.message),
        }
    }
}
