//! The Project Settings window: the values in the tuning files of the engine and the game, by category.

use std::collections::BTreeSet;

use plana_anim::spring_bone::SpringBoneTuning;
use plana_core::json::Json;
use plana_core::reflect::FieldFilter;
use plana_core::string_id::StringId;
use plana_physics::layers::PhysicsLayersParams;
use plana_physics::surface::SurfaceMaterialsParams;
use plana_platform::input::{InputFrame, KeyCode};
use plana_platform::input_prompts::InputPromptParams;
use plana_render_extract::RenderTuning;
use plana_ui::resources::UiRequestedAction;
use plana_world::tuning_file::{find_unsaved_tuning_fields, tuning_file_path};
use plana_world::world::{TuningOwner, TuningSlot};
use plana_world::{Reflect, Resource};

use crate::context::{EditorContext, Window};
use crate::fields::{
    EditorFieldItem, FieldButton, FieldOwner, FieldRow, FieldRows, Level, RowSource, Section,
    Sections, read_at,
};
use crate::input_keys::{BindingRows, KeyRow, add_prompt_rows, list_key_uses, show_key};
use crate::names::UNSAVED_MARK;
use crate::panel::{Panel, PanelAction};
use crate::shell_view::EditorReportItem;

pub(crate) const LIST: &str = "project_settings_rows";

const RENDERING: &str = "editor.project_category.rendering";
const INPUT: &str = "editor.project_category.input";
const PHYSICS: &str = "editor.project_category.physics";
const ANIMATION: &str = "editor.project_category.animation";
const GAME: &str = "editor.project_category.game";

/// The engine's tunings, by category; the game's own come after them.
const ENGINE_TUNINGS: [(&str, &str); 6] = [
    (RENDERING, RenderTuning::RESOURCE_NAME),
    (INPUT, KeyRow::OWNER),
    (INPUT, InputPromptParams::RESOURCE_NAME),
    (PHYSICS, PhysicsLayersParams::RESOURCE_NAME),
    (PHYSICS, SurfaceMaterialsParams::RESOURCE_NAME),
    (ANIMATION, SpringBoneTuning::RESOURCE_NAME),
];

/// What the Project Settings window shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorProjectSettings {
    pub shown: bool,
    pub categories: Vec<EditorReportItem>,
    pub rows: Vec<EditorFieldItem>,
}

pub struct ProjectSettings {
    search: String,
    /// `None` while a search goes through all of them.
    category: Option<&'static str>,
    /// The one that shows again when the search is cleared.
    picked_category: &'static str,
    shown_categories: Vec<&'static str>,
    flipped_sections: BTreeSet<String>,
    /// The list of keys that takes the next pressed one.
    waiting: Option<KeyRow>,
}

impl Default for ProjectSettings {
    fn default() -> Self {
        Self {
            search: String::new(),
            category: Some(RENDERING),
            picked_category: RENDERING,
            shown_categories: Vec::new(),
            flipped_sections: BTreeSet::new(),
            waiting: None,
        }
    }
}

/// The tunings that the window shows, each with its category.
fn list_tunings<'a>(cx: &'a EditorContext) -> Vec<(&'static str, &'a TuningSlot)> {
    let world = cx.world();
    let of_engine = ENGINE_TUNINGS.iter();
    let of_engine =
        of_engine.filter_map(|(category, name)| Some((*category, world.find_tuning(name)?)));
    let is_of_engine = |name| ENGINE_TUNINGS.iter().any(|(_, known)| *known == name);
    // A tuning of view options alone, such as debug drawing, is the View menu's.
    let of_game = world
        .tunings()
        .iter()
        .filter(|slot| !is_of_engine(slot.name) && !slot.saved.members().is_empty());
    of_engine.chain(of_game.map(|slot| (GAME, slot))).collect()
}

fn mark_unsaved(cx: &EditorContext, row: &mut FieldRow, saved: &Json, unsaved: &Json) {
    let (path, current) = match &row.source {
        RowSource::Value(value) => (&value.path, value.held()),
        RowSource::Keys(keys) => (&keys.path, keys.current.clone()),
        _ => return,
    };
    let is_unsaved = match &path[..] {
        [key] => unsaved.contains(key),
        _ => {
            path.first().is_some_and(|key| unsaved.contains(key))
                && *read_at(saved, path) != current
        }
    };
    if is_unsaved {
        let tip = [("tip", row.item.tip.as_str().into())];
        let tip = cx.text_with("editor.details.not_saved", tip);
        row.mark_unsaved(UNSAVED_MARK, tip);
    }
}

/// The key that was pressed for a list of keys. The left button works the Editor itself, so a person types it as "Mouse
/// Left". A modifier is meant by itself only when it goes up again with no other key in between.
fn find_pressed_key(input: &InputFrame) -> Option<KeyCode> {
    let is_meant = |key: &KeyCode| {
        if key.is_modifier() {
            input.was_key_released(*key)
        } else {
            input.was_key_pressed(*key) && *key != KeyCode::MouseLeft
        }
    };
    KeyCode::all().find(is_meant)
}

impl ProjectSettings {
    pub(crate) fn is_waiting_for_key(&self) -> bool {
        self.waiting.is_some()
    }

    fn set_search(&mut self, cx: &mut EditorContext, search: &str) {
        search.clone_into(&mut self.search);
        self.category = search.is_empty().then_some(self.picked_category);
        self.waiting = None;
        cx.shell.scroll_to_start(LIST);
    }
    /// A search that is typed goes on in this category alone.
    fn pick_category(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        let place = asked.item.map(|item| item as usize);
        let Some(&category) = place.and_then(|place| self.shown_categories.get(place)) else {
            return;
        };
        self.picked_category = category;
        self.category = Some(category);
        self.waiting = None;
        cx.shell.scroll_to_start(LIST);
    }

    fn wait_for_key(&mut self, cx: &mut EditorContext, row: KeyRow) {
        let is_same = self
            .waiting
            .take()
            .is_some_and(|waiting| waiting.path == row.path);
        if is_same {
            cx.show_status("");
            return;
        }
        let name = row.path.last().map_or("", String::as_str);
        cx.say_with("editor.project_settings.press_key", [("name", name.into())]);
        self.waiting = Some(row);
    }

    /// Gives the pressed key to the list that waits for one, and returns whether the frame's keys are for that.
    pub(crate) fn take_key(
        &mut self,
        cx: &mut EditorContext,
        input: &InputFrame,
        is_left: bool,
    ) -> bool {
        let Some(row) = self.waiting.take() else {
            return false;
        };
        let is_left = is_left
            || cx.desk.open_window != Some(Window::ProjectSettings)
            || input.was_key_pressed(KeyCode::MouseLeft);
        let pressed = find_pressed_key(input);
        if !is_left && pressed.is_none() {
            self.waiting = Some(row);
            return true;
        }
        cx.show_status("");
        if let Some(key) = pressed.filter(|key| !is_left && *key != KeyCode::Escape) {
            Self::add_key(cx, &row, key);
        }
        !is_left
    }
    fn add_key(cx: &mut EditorContext, row: &KeyRow, key: KeyCode) {
        let bindings = cx.world().tuning_to_json(KeyRow::OWNER, FieldFilter::Saved);
        // An agent may have changed the list while it waited.
        let row = KeyRow {
            current: read_at(&bindings, &row.path).clone(),
            path: row.path.clone(),
        };
        let shown = show_key(key);
        if row.holds(key) {
            cx.say_with(
                "editor.project_settings.key_already",
                [("key", shown.into())],
            );
            return;
        }
        let others = list_key_uses(&bindings, &row.path, key);
        cx.edit_tuning(KeyRow::OWNER, &row.path, row.with_key(key));
        if !others.is_empty() {
            let values = [("key", shown.into()), ("names", others.into())];
            cx.say_with("editor.project_settings.key_shared", values);
        }
    }

    fn add_tuning(
        &self,
        cx: &EditorContext,
        rows: &mut FieldRows,
        category: &str,
        slot: &TuningSlot,
    ) {
        let world = cx.world();
        let live = world.tuning_to_json(slot.name, FieldFilter::Saved);
        let unsaved = find_unsaved_tuning_fields(world, slot);
        let is_saved = unsaved.members().is_empty();
        let mut label = slot.name.to_owned();
        if self.category.is_none() {
            label = format!("{}: {label}", cx.text(category));
        }
        if !is_saved {
            label.push_str(UNSAVED_MARK);
        }
        let owner = FieldOwner::Tuning(slot.name);
        let header = rows.len();
        let is_open = if [KeyRow::OWNER, InputPromptParams::RESOURCE_NAME].contains(&slot.name) {
            let is_open = rows.add_opener(Level::Section, slot.name.to_owned(), label);
            if is_open && slot.name == KeyRow::OWNER {
                let waiting = self.waiting.as_ref().map(|row| &row.path[..]);
                BindingRows {
                    cx,
                    rows,
                    live: &live,
                    waiting,
                }
                .add_all();
            } else if is_open {
                add_prompt_rows(cx, rows, slot.name, &live);
            }
            is_open
        } else {
            let section = Section {
                name: slot.name,
                label,
                owner: owner.clone(),
                path: &[],
                is_removable: false,
            };
            rows.add_section(&section, slot.info, &live)
        };
        for row in rows.since(header) {
            row.offer_reset(&slot.defaults);
            mark_unsaved(cx, row, &slot.saved, &unsaved);
        }
        if slot.owner == TuningOwner::Engine {
            rows.since(header)[0].item.note = cx.text("editor.project_settings.every_game");
        }
        if !is_open {
            return;
        }
        if !is_saved {
            let label = cx.text("editor.project_settings.discard");
            rows.add_button(owner.clone(), FieldButton::Reset, label);
        }
        let file = [("file", tuning_file_path(slot).into())];
        let label = cx.text_with("editor.project_settings.save", file);
        rows.add_button(owner, FieldButton::Save, label);
    }

    fn list_rows(&self, cx: &EditorContext) -> Vec<FieldRow> {
        let mut rows = FieldRows::new(Sections {
            flipped: &self.flipped_sections,
            shows_all: !self.search.is_empty(),
        });
        for (category, slot) in list_tunings(cx) {
            if self.category.is_none_or(|picked| picked == category) {
                self.add_tuning(cx, &mut rows, category, slot);
            }
        }
        rows.finish(&self.search)
    }
}

impl Panel for ProjectSettings {
    const SCREEN: &'static str = "engine://editor/ui/panels/project_settings.ui.json";
    const PARENT: &'static str = "root";
    type View = EditorProjectSettings;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.project_search", |window, cx, asked| {
            window.set_search(cx, &asked.text);
        }),
        ("editor.project_category", Self::pick_category),
    ];
    const FIELD_LIST: Option<&'static str> = Some(LIST);

    fn run_row_action(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        if asked.action.text() == "editor.field_key_add" {
            if let Some(RowSource::Keys(row)) = cx.fields.shown_rows(LIST).find(asked) {
                let row = row.clone();
                self.wait_for_key(cx, row);
            }
        } else if let Some(section) = cx.answer_row(LIST, asked)
            && self.search.is_empty()
            && !self.flipped_sections.remove(&section)
        {
            self.flipped_sections.insert(section);
        }
    }

    fn update(&mut self, cx: &mut EditorContext) {
        if cx.desk.open_window != Some(Window::ProjectSettings) {
            self.waiting = None;
            *cx.shell.view() = EditorProjectSettings::default();
            return;
        }
        self.shown_categories = list_tunings(cx)
            .iter()
            .map(|(category, _)| *category)
            .collect();
        self.shown_categories.dedup();
        let categories = self
            .shown_categories
            .iter()
            .map(|category| EditorReportItem {
                label: cx.text(category),
                style: StringId::new(if self.category == Some(category) {
                    "editor_selected"
                } else {
                    "row"
                }),
                ..EditorReportItem::default()
            });
        let categories = categories.collect();
        let rows = self.list_rows(cx);
        let rows = cx.show_rows(LIST, rows);
        *cx.shell.view() = EditorProjectSettings {
            shown: true,
            categories,
            rows,
        };
    }
}
