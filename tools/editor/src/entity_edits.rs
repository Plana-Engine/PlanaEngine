//! What a person does with the selected entities.

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect as _;
use plana_core::uuid::Uuid;
use plana_world::components::ChildOf;
use plana_world::entity::EntityId;
use plana_world::prefab::authoring::{copy_entities, find_instance_of};

use crate::context::EditorContext;
use crate::names::{entity_label, uuid_text};
use crate::selection::Selection;
use crate::shortcuts::ShortcutCommand;

/// How an edit of several entities went.
#[derive(Default)]
struct SelectedEdits {
    /// What the command answered for each one that was done.
    answers: Vec<Json>,
    /// Why each of the others was refused.
    refused: Vec<String>,
}

pub(crate) fn read_uuids(list: &Json) -> Vec<Uuid> {
    list.texts().filter_map(Uuid::parse).collect()
}

impl EditorContext<'_> {
    pub fn has_selected(&self) -> bool {
        let active = self.selection.active();
        active.is_some_and(|entity| self.world().entities().is_alive(entity))
    }
    /// The newest selected entity. Without one the status bar says to select it.
    pub fn require_selected(&mut self) -> Option<EntityId> {
        if self.has_selected() {
            return self.selection.active();
        }
        self.say(if self.effect.is_some() {
            "editor.status.not_for_emitters"
        } else {
            "editor.status.select_first"
        });
        None
    }
    pub(crate) fn require_selected_uuid(&mut self) -> Option<Uuid> {
        let entity = self.require_selected()?;
        self.world().entities().uuid(entity)
    }
    pub(crate) fn select_none(&mut self) {
        self.selection.clear();
        self.select_emitter(None);
    }
    fn list_topmost_selected(&self) -> Vec<EntityId> {
        self.selection.list_topmost(self.world())
    }
    /// Selects all of a box, a list or a range. The root of the open prefab stays out when there is something else: it
    /// cannot be moved or deleted, and would carry its parts, so neither could they.
    pub(crate) fn select_range(&mut self, mut range: Vec<EntityId>) {
        let root = self.runtime().find_open_prefab_root();
        if range.iter().any(|entity| Some(*entity) != root) {
            range.retain(|entity| Some(*entity) != root);
        }
        if range != self.selection.all() {
            self.selection.set_range(range);
        }
    }
    pub(crate) fn select_uuids(&mut self, uuids: &[Uuid]) {
        self.selection.clear();
        for uuid in uuids {
            if let Some(entity) = self.world().entities().find_by_uuid(*uuid) {
                self.selection.add(entity);
            }
        }
    }

    /// Runs the command as one undo step for each topmost selected entity that `make_params` gives parameters for.
    fn edit_each_selected(
        &mut self,
        command: &str,
        make_params: impl Fn(&Self, EntityId) -> Option<Json>,
    ) -> SelectedEdits {
        let entities = self.list_topmost_selected().into_iter();
        let edits: Vec<_> = entities
            .filter_map(|entity| {
                let mut params = make_params(self, entity)?;
                params.set("uuid", uuid_text(self.world(), entity));
                Some(params)
            })
            .collect();
        self.as_one_step(|cx| {
            let mut result = SelectedEdits::default();
            for params in &edits {
                match cx.invoke(command, params) {
                    Ok(answer) => result.answers.push(answer),
                    Err(error) => result.refused.push(error.message),
                }
            }
            result
        })
    }
    fn add_refused(&mut self, edits: &SelectedEdits) {
        if let Some(reason) = edits.refused.first() {
            let note = self.text_with(
                "editor.status.refused",
                [
                    ("count", edits.refused.len().into()),
                    ("reason", reason.as_str().into()),
                ],
            );
            self.add_status(&format!("; {note}"));
        }
    }

    /// Runs a command that makes entities and selects what it made.
    fn select_new_entities(
        &mut self,
        command: &str,
        params: &Json,
        one: &str,
        several: &str,
    ) -> bool {
        let Ok(made) = self.invoke(command, params) else {
            return false;
        };
        let roots = read_uuids(&made["root_uuids"]);
        self.select_uuids(&roots);
        if roots.len() == 1 {
            self.say_with(one, [("name", made["name"].clone())]);
        } else {
            self.say_with(several, [("count", roots.len().into())]);
        }
        true
    }

    pub(crate) fn duplicate_selected(&mut self) {
        if let Some(emitter) = self.selected_emitter().map(str::to_owned) {
            self.add_emitter(Some(&emitter));
        } else if self.require_selected().is_some() {
            self.duplicate_selected_entities();
        }
    }
    /// Says whether there are copies now, which are selected then.
    pub(crate) fn duplicate_selected_entities(&mut self) -> bool {
        let world = self.world();
        let roots = self.list_topmost_selected();
        let is_of_game = roots.iter().any(|root| world.is_spawned_at_runtime(*root));
        let mut uuids = roots.iter().map(|root| Json::from(uuid_text(world, *root)));
        let params = json_object! {
            "uuid": uuids.next().unwrap_or_default(),
            "with_uuids": uuids.collect::<Vec<_>>(),
        };
        let is_copied = self.select_new_entities(
            "entity_duplicate",
            &params,
            "editor.status.duplicated",
            "editor.status.duplicated_several",
        );
        if is_copied && is_of_game {
            let note = self.text("editor.status.duplicated_from_game");
            self.add_status(&format!("; {note}"));
        }
        is_copied
    }

    /// To the system's clipboard, so that another window can paste it. Returns whether it worked.
    pub(crate) fn copy_selected(&mut self) -> bool {
        if self.require_selected().is_none() {
            return false;
        }
        let roots = self.list_topmost_selected();
        let copied = match copy_entities(self.world(), &roots) {
            Ok(copied) => copied.to_canonical_text(),
            Err(error) => {
                self.show_error(error.message);
                return false;
            }
        };
        self.runtime_mut().platform().set_clipboard_text(&copied);
        if let [only] = *roots {
            let name = entity_label(self.world(), only);
            self.say_with("editor.status.copied", [("name", name.into())]);
        } else {
            self.say_with(
                "editor.status.copied_several",
                [("count", roots.len().into())],
            );
        }
        true
    }

    pub(crate) fn paste_copied(&mut self) {
        let text = self.runtime_mut().platform().clipboard_text();
        let copied = Json::parse(text.as_bytes()).unwrap_or_default();
        if copied["entities"].elements().is_empty() {
            self.say("editor.status.nothing_to_paste");
            return;
        }
        self.select_new_entities(
            "entity_paste",
            &json_object! { "copied": copied },
            "editor.status.pasted",
            "editor.status.pasted_several",
        );
    }

    pub(crate) fn delete_selected(&mut self) {
        if let Some(emitter) = self.selected_emitter().map(str::to_owned) {
            self.delete_emitter(&emitter);
            return;
        }
        if self.require_selected().is_none() {
            return;
        }
        let world = self.world();
        let roots = self.list_topmost_selected();
        let name = entity_label(world, roots[0]);
        let removed = self.edit_each_selected("entity_despawn", |_, _| Some(Json::object()));
        if removed.answers.is_empty() {
            return;
        }
        self.selection.forget_dead(&self.commands.runtime().world);
        let keys = self.describe_key(ShortcutCommand::Undo).into();
        if removed.answers.len() == 1 && removed.refused.is_empty() {
            let values = [("name", name.into()), ("keys", keys)];
            self.say_with("editor.status.deleted", values);
        } else {
            let values = [("count", removed.answers.len().into()), ("keys", keys)];
            self.say_with("editor.status.deleted_several", values);
        }
        let links = removed.answers.iter();
        let links = links.flat_map(|answer| answer["broken_links"].elements());
        // An entity deleted after the one that it named is gone too.
        let holders = links.filter_map(|link| Uuid::parse(link.str_or("uuid", "")));
        let entities = self.world().entities();
        let broken = holders
            .filter(|&holder| entities.find_by_uuid(holder).is_some())
            .count();
        if broken > 0 {
            let note = self.text_with("editor.status.links_broken", [("count", broken.into())]);
            self.add_status(&format!("; {note}"));
        }
        self.add_refused(&removed);
    }

    /// Hangs the dragged entity, and the others with it when it is selected, under this one, or under none.
    pub(crate) fn attach_entities(&mut self, dragged: &str, parent: Option<Uuid>) {
        let dragged = Uuid::parse(dragged);
        let dragged = dragged.and_then(|uuid| self.world().entities().find_by_uuid(uuid));
        let Some(dragged) = dragged else {
            return;
        };
        if !self.selection.contains(dragged) {
            self.selection.set(dragged);
        }
        let attached = self.edit_each_selected("entity_patch", |cx, entity| {
            let world = cx.world();
            let now = world.get::<ChildOf>(entity);
            let now = now.and_then(|child| child.parent).map(|parent| parent.id);
            if now == parent || world.entities().uuid(entity) == parent {
                return None;
            }
            let mut params = json_object! { "keep_world_transform": true };
            match parent {
                Some(parent) => {
                    let link = json_object! { "parent": parent.to_string() };
                    params["components"].set(ChildOf::NAME, link);
                }
                None => params.set("remove_components", vec![Json::from(ChildOf::NAME)]),
            }
            Some(params)
        });
        if !attached.answers.is_empty() && !attached.refused.is_empty() {
            let count = [("count", attached.answers.len().into())];
            self.show_error(self.text_with("editor.status.attached", count));
            self.add_refused(&attached);
        }
    }

    /// The selected instance of a prefab, when it can become plain entities.
    pub(crate) fn find_unpackable(&self) -> Option<EntityId> {
        let runtime = self.runtime();
        let active = self.selection.active()?;
        let instance = find_instance_of(&runtime.world, active)?;
        let can = instance.root == active
            && runtime.find_open_prefab_root() != Some(active)
            && !runtime.has_play_started();
        can.then_some(active)
    }
    pub(crate) fn unpack_selected(&mut self) {
        let Some(root) = self.find_unpackable() else {
            return;
        };
        let params = json_object! { "uuid": uuid_text(self.world(), root) };
        if self.run("prefab_unpack", &params) {
            let name = entity_label(self.world(), root);
            self.say_with("editor.status.unpacked", [("name", name.into())]);
        }
    }

    /// Takes back or repeats an edit, and says what changed.
    pub(crate) fn take_back_edit(&mut self, command: ShortcutCommand) {
        let (command, label) = match command {
            ShortcutCommand::Redo => ("edit_redo", "editor.item.redo"),
            _ => ("edit_undo", "editor.item.undo"),
        };
        if self.drag.is_going() && !self.cancel_pointer_drag() {
            return;
        }
        let Ok(done) = self.invoke(command, &Json::object()) else {
            return;
        };
        let mut told = Vec::new();
        let problems = &done["problems"];
        if problems.is_empty() || !done["changes"].elements().is_empty() {
            told.push(self.describe_taken_back(&done));
        }
        told.extend(problems.texts().map(str::to_owned));
        self.show_status(format!("{}: {}", self.text(label), told.join("; ")));
        if done["by"].as_str() == Some("agent") {
            let summary = done.str_or("summary", "");
            let told = format!("{command}: the person ran it on your edit: {summary}");
            self.later(move |_, panels| panels.ai_chat.tell_agent(&told));
        }
        let revived = read_uuids(&done["revived_uuids"]);
        if !revived.is_empty() {
            let mut back = Selection::default();
            let entities = self.world().entities();
            for entity in revived
                .into_iter()
                .filter_map(|id| entities.find_by_uuid(id))
            {
                back.add(entity);
            }
            let topmost = back.list_topmost(self.world());
            self.selection.set_range(topmost);
        }
    }

    fn describe_taken_back(&self, answer: &Json) -> String {
        let changes = answer["changes"].elements();
        let list_different = |key: &str| {
            let mut texts: Vec<&str> = Vec::new();
            for text in changes.iter().filter_map(|change| change[key].as_str()) {
                if !texts.contains(&text) {
                    texts.push(text);
                }
            }
            texts
        };
        let targets = list_different("Target");
        let Some(first) = targets.first() else {
            return answer["summary"].as_str().unwrap_or_default().to_owned();
        };
        let mut what = if targets.len() == 1 {
            (*first).to_owned()
        } else {
            self.text_with(
                "editor.status.taken_back_more",
                [
                    ("name", (*first).into()),
                    ("count", (targets.len() - 1).into()),
                ],
            )
        };
        if let [only] = *list_different("what") {
            what = format!("{what}, {only}");
        }
        if answer["by"].as_str() == Some("agent") {
            what = self.text_with("editor.status.taken_back_by_ai", [("what", what.into())]);
        }
        what
    }
}
