//! What happens to edits that no file has yet.

use plana_agent::unsaved::{UnsavedWork, WorkLostBy};
use plana_core::json_object;
use plana_core::string_id::StringId;
use plana_runtime::runtime::UnsavedScene;
use plana_world::scene::edits::EditKind;

use crate::context::{EditorContext, EditorTask};
use crate::dialogs::{Dialog, DialogState, EditorDialog, Next};

/// Asks before a step that loses unsaved work, or that stops the AI in the chat.
pub struct Unsaved {
    pub step: WorkLostBy,
    pub then: Option<EditorTask>,
}

fn list_scene(cx: &EditorContext, scene: &UnsavedScene, view: &mut EditorDialog) {
    const MOST_ENTITIES: usize = 6;
    let world = cx.world();
    let count = scene.edits.len();
    let name = scene
        .path
        .map_or_else(|| cx.text("editor.dialog.new_scene"), str::to_owned);
    let values = [("scene", name.into()), ("count", count.into())];
    view.add_line(cx.text_with("editor.dialog.unsaved_scene", values));
    // The entities of another scene are not here to be named.
    if scene.path != cx.runtime().scene_path() {
        return;
    }
    for (uuid, edits) in scene.edits.iter().take(MOST_ENTITIES) {
        let entity = world.entities().find_by_uuid(uuid);
        let now = entity.map(|entity| world.name_of(entity));
        let name = now.or(edits.new_name()).filter(|name| !name.is_empty());
        let name = name.map_or_else(|| uuid.to_string(), str::to_owned);
        let text = match edits.kind {
            EditKind::Spawned => "editor.dialog.unsaved_new",
            EditKind::Despawned => "editor.dialog.unsaved_deleted",
            EditKind::Changed => "editor.dialog.unsaved_changed",
        };
        view.add_line(cx.text_with(text, [("name", name.into())]));
    }
    if count > MOST_ENTITIES {
        let more = [("count", (count - MOST_ENTITIES).into())];
        view.add_styled_line(
            cx.text_with("editor.dialog.unsaved_more", more),
            "editor_muted",
        );
    }
}

impl Dialog for Unsaved {
    fn show(&self, cx: &EditorContext, _state: &DialogState, view: &mut EditorDialog) {
        let work = UnsavedWork::find(cx.runtime(), self.step);
        for scene in &work.scenes {
            list_scene(cx, scene, view);
        }
        for path in &work.particle_effects {
            let path = [("path", (*path).into())];
            view.add_line(cx.text_with("editor.dialog.unsaved_effect", path));
        }
        for (count, text) in [
            (work.tunings.len(), "editor.dialog.unsaved_tuning"),
            (work.materials.len(), "editor.dialog.unsaved_materials"),
        ] {
            if count > 0 {
                view.add_line(cx.text_with(text, [("count", count.into())]));
            }
        }
        if cx.stops_ai_work(self.step) {
            view.add_styled_line(cx.text("editor.dialog.ai_works"), "editor_question");
        }
        if work.is_empty() {
            view.title = cx.text("editor.dialog.quit_title");
            view.confirm = cx.text("editor.dialog.quit");
        } else {
            view.title = cx.text("editor.dialog.unsaved_title");
            view.confirm = cx.text("editor.dialog.save");
            view.show_discard = true;
        }
    }
    fn confirm(&mut self, cx: &mut EditorContext, _state: &mut DialogState) -> Next {
        if let Some(then) = self.then.take() {
            cx.save_unsaved_and_go_on(self.step, then);
        }
        Next::Close
    }
    fn discard(&mut self, cx: &mut EditorContext) {
        // They outlive every other step, so the dialog did not name them.
        if self.step == WorkLostBy::Quitting {
            cx.discard_effect_edits();
        }
        cx.tasks.extend(self.then.take());
    }
    /// Without unsaved work it closes the Editor.
    fn confirm_saves(&self, cx: &EditorContext) -> bool {
        !UnsavedWork::find(cx.runtime(), self.step).is_empty()
    }
}

/// Offers the edits of a run that crashed.
pub struct Recover;

impl Dialog for Recover {
    fn show(&self, cx: &EditorContext, state: &DialogState, view: &mut EditorDialog) {
        view.title = cx.text("editor.dialog.restore_title");
        view.confirm = cx.text("editor.dialog.restore");
        view.show_discard = true;
        view.discard = StringId::new("editor.dialog.discard_kept");
        // It needs an answer, unless the scene of the edits does not open.
        view.show_cancel = state.error.is_some();
        view.cancel = StringId::new("editor.dialog.later");
        let Some(leftover) = cx.commands.kept_edits().leftover() else {
            return;
        };
        view.add_line(cx.text("editor.dialog.leftover"));
        let count = leftover.entity_count();
        if count > 0 {
            let new_scene = || cx.text("editor.dialog.new_scene");
            let scene = leftover.scene_path.clone().unwrap_or_else(new_scene);
            let values = [("count", count.into()), ("scene", scene.into())];
            view.add_line(cx.text_with("editor.dialog.leftover_entities", values));
        }
        for name in leftover.tunings.members().keys() {
            let name = [("name", name.as_str().into())];
            view.add_line(cx.text_with("editor.dialog.leftover_tuning", name));
        }
        let materials = leftover.materials.members().len();
        if materials > 0 {
            let count = [("count", materials.into())];
            view.add_line(cx.text_with("editor.dialog.leftover_materials", count));
        }
        for path in leftover.particle_effects.members().keys() {
            let path = [("path", path.as_str().into())];
            view.add_line(cx.text_with("editor.dialog.leftover_effect", path));
        }
        if state.error.is_some() {
            view.add_line(cx.text("editor.dialog.leftover_later"));
        }
    }
    fn confirm(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        match cx.recover_leftover_edits() {
            Ok(()) => Next::Close,
            Err(error) => state.fail(error.message),
        }
    }
    fn discard(&mut self, cx: &mut EditorContext) {
        cx.run("scene_recover", &json_object! { "action": "discard" });
    }
    fn cancel(&mut self, cx: &mut EditorContext) {
        cx.run("scene_recover", &json_object! { "action": "put_off" });
    }
    fn update(&mut self, cx: &mut EditorContext, _state: &mut DialogState) -> Next {
        if cx.commands.kept_edits().leftover().is_none() {
            Next::Close
        } else {
            Next::Stay
        }
    }
}
