//! The Changes page: what no file has yet, to save or to discard one by one.

use plana_agent::EditSource;
use plana_agent::unsaved::{UnsavedWork, WorkLostBy};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_ui::resources::UiRequestedAction;
use plana_world::tuning_file::find_unsaved_tuning_fields;
use plana_world::{Reflect, Resource};

use crate::context::EditorContext;
use crate::dialogs::SavePath;
use crate::panel::{Panel, PanelAction};
use crate::shell_view::EditorReportItem;

/// What the Changes page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorChanges {
    /// With how many changes there are
    pub tab: String,
    /// Label is what was changed, Value the changes, Third who made them
    pub rows: Vec<EditorReportItem>,
    /// Beside the buttons
    pub note: String,
    #[field(default = true)]
    pub none: bool,
}

#[derive(Clone, Copy)]
enum ChangeKind {
    Entity(Uuid),
    Tuning,
    Material,
    ParticleEffect,
}

#[derive(Clone)]
struct Change {
    kind: ChangeKind,
    name: String,
}

/// The unsaved changes are the same as long as this is.
#[derive(Clone, PartialEq)]
struct Moment {
    scene_generation: u64,
    edits_recorded: u64,
    file_revision: u64,
    commands_run: u64,
    language: String,
}

#[derive(Default)]
pub struct Changes {
    listed: Vec<Change>,
    counted_at: Option<Moment>,
    listed_at: Option<Moment>,
}

fn read_moment(cx: &EditorContext) -> Moment {
    let runtime = cx.runtime();
    let edits = runtime.scene_edits();
    Moment {
        scene_generation: runtime.scene_generation(),
        edits_recorded: edits.record_count(),
        file_revision: edits.file_revision(),
        commands_run: cx.commands.commands_run(),
        language: cx.shell.language().to_owned(),
    }
}

/// The changes that have a file of their own, beside those of the scene.
fn find_other_changes(cx: &EditorContext) -> Vec<Change> {
    let work = UnsavedWork::find(cx.runtime(), WorkLostBy::Quitting);
    let tunings = work.tunings.into_iter().map(str::to_owned);
    let effects = work.particle_effects.into_iter().map(str::to_owned);
    let with_kind = |kind| move |name| Change { kind, name };
    tunings
        .map(with_kind(ChangeKind::Tuning))
        .chain(
            work.materials
                .into_iter()
                .map(with_kind(ChangeKind::Material)),
        )
        .chain(effects.map(with_kind(ChangeKind::ParticleEffect)))
        .collect()
}

fn read_text(object: &Json, key: &str) -> String {
    object.get(key).as_str().unwrap_or_default().to_owned()
}

fn describe_changes(changes: &Json) -> String {
    let changes = changes.elements().iter().map(|change| {
        let mut text = read_text(change, "What");
        if change.contains("Now") {
            let [before, now] = ["InFile", "Now"].map(|key| read_text(change, key));
            text.push_str(&format!(" {before} \u{2192} {now}"));
        }
        text
    });
    changes.collect::<Vec<_>>().join(", ")
}

fn describe_editors(cx: &EditorContext, changes: &Json) -> String {
    let is_by = |who| {
        let mut changes = changes.elements().iter();
        changes.any(|change| change.get("By").as_str() == Some(who))
    };
    match (is_by("person"), is_by("agent")) {
        (true, true) => cx.text("editor.changes.you_and_ai"),
        (true, false) => cx.text("editor.changes.you"),
        (false, true) => "AI".to_owned(),
        (false, false) => String::new(),
    }
}

/// The unsaved changes of the scene, by the names of their entities.
fn list_entities(cx: &mut EditorContext) -> Result<Vec<(Change, EditorReportItem)>> {
    let nothing = Json::object();
    let listed = cx
        .commands
        .invoke("scene_changes", &nothing, &EditSource::Person)?;
    let entities = listed.get("Entities").elements().iter();
    let rows = entities.filter_map(|entity| {
        let uuid = read_text(entity, "Uuid");
        let kind = ChangeKind::Entity(Uuid::parse(&uuid)?);
        let name = Some(read_text(entity, "Name")).filter(|name| !name.is_empty());
        let name = name.unwrap_or(uuid);
        let changes = entity.get("Changes");
        let is_in_file = entity.get("State").as_str() == Some("changed");
        let row = EditorReportItem {
            label: name.clone(),
            value: describe_changes(changes),
            third: describe_editors(cx, changes),
            style: StringId::new(if is_in_file {
                "editor_body"
            } else {
                "editor_question"
            }),
            ..EditorReportItem::default()
        };
        Some((Change { kind, name }, row))
    });
    let mut rows: Vec<_> = rows.collect();
    rows.sort_by(|(a, _), (b, _)| a.name.cmp(&b.name));
    Ok(rows)
}

fn describe_other(cx: &EditorContext, change: &Change) -> String {
    match change.kind {
        ChangeKind::Entity(_) => String::new(),
        ChangeKind::Tuning => {
            let world = cx.world();
            let unsaved = world.find_tuning(&change.name);
            let unsaved = unsaved.map(|slot| find_unsaved_tuning_fields(world, slot));
            let fields: Vec<_> = unsaved
                .iter()
                .flat_map(|unsaved| unsaved.members().keys().cloned())
                .collect();
            let fields = [("fields", fields.join(", ").into())];
            cx.text_with("editor.changes.setting", fields)
        }
        ChangeKind::Material => cx.text("editor.changes.material"),
        ChangeKind::ParticleEffect => cx.text("editor.changes.particle_effect"),
    }
}

/// Returns what the status bar says.
fn save(cx: &mut EditorContext, change: &Change) -> Result<String> {
    let name = change.name.as_str();
    let (command, params) = match change.kind {
        ChangeKind::Entity(uuid) => (
            "scene_save",
            json_object! { "Uuids": vec![Json::from(uuid.to_string())] },
        ),
        ChangeKind::Tuning => ("tuning_save", json_object! { "Domain": name }),
        ChangeKind::Material => ("material_save", json_object! { "Path": name }),
        ChangeKind::ParticleEffect => ("particle_save", json_object! { "Path": name }),
    };
    let saved = cx.invoke(command, &params)?;
    let count = saved.get("EditedEntities").as_u32().unwrap_or(1);
    Ok(cx.describe_saved(&name_with_others(cx, name, count), &saved))
}

/// Returns how many entities went back.
fn discard(cx: &mut EditorContext, change: &Change) -> Result<u32> {
    let name = change.name.as_str();
    let (command, params) = match change.kind {
        ChangeKind::Entity(uuid) => (
            "scene_discard",
            json_object! { "Uuids": vec![Json::from(uuid.to_string())] },
        ),
        ChangeKind::Tuning => {
            let saved = cx.world().find_tuning(name);
            let saved = saved.map_or_else(Json::object, |slot| slot.saved.clone());
            (
                "tuning_patch",
                json_object! { "Domain": name, "Patch": saved },
            )
        }
        ChangeKind::Material => match cx.runtime().saved_material_look(name).cloned() {
            Some(saved) => (
                "material_patch",
                json_object! { "Path": name, "Patch": saved },
            ),
            None => ("material_reset", json_object! { "Path": name }),
        },
        ChangeKind::ParticleEffect => ("particle_reset", json_object! { "Path": name }),
    };
    let discarded = cx.invoke(command, &params)?;
    let count = discarded.get("DiscardedUuids").elements().len();
    Ok(u32::try_from(count).unwrap_or(u32::MAX))
}

/// One undo step brings them all back.
fn discard_everything(cx: &mut EditorContext) -> Result<()> {
    let edited = cx.runtime().scene_edits().iter();
    let uuids: Vec<_> = edited
        .map(|(uuid, _)| Json::from(uuid.to_string()))
        .collect();
    cx.as_one_step(|cx| {
        let mut done = Ok(());
        if !uuids.is_empty() {
            let params = json_object! { "Uuids": uuids };
            done = cx.invoke("scene_discard", &params).map(|_| ());
        }
        for change in find_other_changes(cx) {
            let discarded = discard(cx, &change).map(|_| ());
            done = done.and(discarded);
        }
        done
    })
}

fn name_with_others(cx: &EditorContext, name: &str, count: u32) -> String {
    if count > 1 {
        let values = [("name", name.into()), ("count", (count - 1).into())];
        cx.text_with("editor.changes.and_more", values)
    } else {
        name.to_owned()
    }
}

fn say_discarded(cx: &mut EditorContext, discarded: Result<String>) {
    match discarded {
        Ok(name) => cx.say_with("editor.changes.discarded", [("name", name.into())]),
        Err(error) => {
            let reason = [("reason", error.message.into())];
            cx.show_error(cx.text_with("editor.changes.discard_failed", reason));
        }
    }
}

fn show_count(cx: &mut EditorContext) {
    let count = cx.runtime().scene_edits().len() + find_other_changes(cx).len();
    let tab = if count == 0 {
        cx.text("editor.panel.changes")
    } else {
        cx.text_with("editor.changes.tab", [("count", count.into())])
    };
    let view = cx.shell.view::<EditorChanges>();
    view.tab = tab;
    view.none = count == 0;
}

impl Changes {
    fn list(&mut self, cx: &mut EditorContext) {
        let (mut rows, error) = match list_entities(cx) {
            Ok(rows) => (rows, None),
            Err(error) => (Vec::new(), Some(error.message)),
        };
        for change in find_other_changes(cx) {
            let row = EditorReportItem {
                label: change.name.clone(),
                value: describe_other(cx, &change),
                ..EditorReportItem::default()
            };
            rows.push((change, row));
        }
        let note = error.unwrap_or_else(|| {
            cx.text(if rows.is_empty() {
                "editor.changes.all_saved"
            } else {
                "editor.changes.not_saved"
            })
        });
        let view = cx.shell.view::<EditorChanges>();
        view.note = note;
        (self.listed, view.rows) = rows.into_iter().unzip();
    }

    fn asked_change(&self, asked: &UiRequestedAction) -> Option<Change> {
        self.listed.get(asked.item()?).cloned()
    }

    fn pick(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        let Some(ChangeKind::Entity(uuid)) = self.asked_change(asked).map(|change| change.kind)
        else {
            return;
        };
        match cx.world().entities().find_by_uuid(uuid) {
            Some(entity) => cx.selection.set(entity),
            None => cx.say("editor.changes.is_deleted"),
        }
    }

    fn save_asked(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        let Some(change) = self.asked_change(asked) else {
            return;
        };
        let is_of_scene = matches!(change.kind, ChangeKind::Entity(_));
        if is_of_scene && cx.runtime().scene_path().is_none() {
            cx.open_dialog(SavePath::new(None));
            return;
        }
        match save(cx, &change) {
            Ok(status) => cx.show_status(status),
            Err(error) => {
                let reason = [("reason", error.message.into())];
                cx.show_error(cx.text_with("editor.status.save_failed", reason));
            }
        }
    }

    fn discard_asked(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        if let Some(change) = self.asked_change(asked) {
            let discarded = discard(cx, &change);
            let discarded = discarded.map(|count| name_with_others(cx, &change.name, count));
            say_discarded(cx, discarded);
        }
    }
}

fn discard_all(_: &mut Changes, cx: &mut EditorContext, _: &UiRequestedAction) {
    let discarded = discard_everything(cx);
    let discarded = discarded.map(|()| cx.text("editor.changes.every_change"));
    say_discarded(cx, discarded);
}

impl Panel for Changes {
    const SCREEN: &'static str = "engine://editor/ui/panels/changes.ui.json";
    const PARENT: &'static str = "tools";
    type View = EditorChanges;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.changes_discard", Self::discard_asked),
        ("editor.changes_discard_all", discard_all),
        ("editor.changes_pick", Self::pick),
        ("editor.changes_save", Self::save_asked),
    ];

    fn update(&mut self, cx: &mut EditorContext) {
        let now = Some(read_moment(cx));
        if self.counted_at != now {
            self.counted_at = now;
            show_count(cx);
        }
        if cx.shell.find_node("page_changes").is_some() && self.listed_at != self.counted_at {
            self.list(cx);
            // Asking for the list was a command too.
            self.counted_at = Some(read_moment(cx));
            self.listed_at.clone_from(&self.counted_at);
        }
    }
}
