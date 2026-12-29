//! The Details page: the components, materials and humanoid bones of the selected entity. An edit of a component goes to
//! every selected one.

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::names::file_name;
use plana_core::uuid::Uuid;
use plana_ui::resources::UiRequestedAction;
use plana_world::components::{Name, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::Prefab;
use plana_world::prefab::authoring::find_instance_of;
use plana_world::world::World;
use plana_world::{Reflect, Resource};

use crate::component_rows::{add_component_rows, component_of, is_edited_by_people};
use crate::context::EditorContext;
use crate::dialogs::{DialogChoice, Picker};
use crate::entity_notes::list_entity_notes;
use crate::fields::{EditorFieldItem, FieldRow, FieldRows, Section, Sections, ShownRows};
use crate::humanoid_bones::HumanoidBones;
use crate::material_rows::add_material_rows;
use crate::names::{UNSAVED_MARK, entity_label, space_words};
use crate::panel::{Panel, PanelAction};

pub(crate) const LIST: &str = "inspector_rows";

/// What the Details page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorDetails {
    pub title: String,
    pub note: String,
    pub can_add: bool,
    pub can_open_prefab: bool,
    pub search: String,
    pub rows: Vec<EditorFieldItem>,
}

#[derive(Default)]
pub struct Details {
    search: String,
    shown_entity: Option<EntityId>,
    /// A component that was added, to scroll to.
    added: Option<&'static str>,
    pub(crate) bones: HumanoidBones,
}

fn is_under_instance(world: &World, entity: EntityId) -> bool {
    let mut next = world.parent_of(entity);
    while let Some(above) = next {
        if world.has::<Prefab>(above) {
            return true;
        }
        next = world.parent_of(above);
    }
    false
}

/// The component and what it needs, as `entity_patch` takes them; empty when the entity has it.
fn list_with_required(world: &World, entity: EntityId, component: &'static str) -> Json {
    let mut listed = Json::object();
    let mut waiting = vec![component];
    while let Some(name) = waiting.pop() {
        let pool = world.pool_by_name(name);
        let is_missing = pool.is_some_and(|pool| !pool.contains(entity));
        if is_missing && !listed.contains(name) {
            listed.set(name, Json::object());
            waiting.extend(
                pool.into_iter()
                    .flat_map(|pool| pool.info().required_components),
            );
        }
    }
    listed
}

impl Details {
    fn set_search(&mut self, cx: &mut EditorContext, search: &str) {
        if self.search != search {
            cx.shell.scroll_to_start(LIST);
        }
        search.clone_into(&mut self.search);
    }

    fn describe_note(cx: &EditorContext, entity: EntityId) -> String {
        let world = cx.world();
        let mut note = String::new();
        if cx.runtime().find_open_prefab_root() == Some(entity) {
            note = cx.text("editor.details.prefab_root");
        }
        if let Some(instance) = find_instance_of(world, entity) {
            let values = [
                ("prefab", file_name(instance.prefab.as_str()).into()),
                ("count", instance.live_instance_count.into()),
            ];
            note = cx.text_with("editor.details.prefab_instances", values);
        } else if is_under_instance(world, entity) {
            note = cx.text("editor.details.added_under_instance");
        }
        // The preview stage around an open prefab says so itself.
        if world.is_spawned_at_runtime(entity) && !cx.runtime().is_preview_stage_shown() {
            note = cx.text("editor.details.made_by_game");
        }
        for more in list_entity_notes(cx, entity) {
            if !note.is_empty() {
                note.push('\n');
            }
            note.push_str(&more);
        }
        note
    }

    fn list_rows(&self, cx: &EditorContext, entity: EntityId) -> Vec<FieldRow> {
        let world = cx.world();
        let mut rows = FieldRows::new(Sections {
            flipped: &cx.layout.flipped_sections,
            shows_all: !self.search.is_empty(),
        });
        // Where the entity is comes first, then the others by name.
        let mut pools = world.pools_of(entity);
        pools.sort_by_key(|pool| pool.info().name != Transform::NAME);
        for pool in pools.into_iter().filter(|pool| is_edited_by_people(*pool)) {
            let name = pool.info().name;
            let section = Section {
                name,
                label: space_words(name),
                owner: component_of(world, entity, name),
                path: &[],
                is_removable: name != Name::NAME,
            };
            add_component_rows(cx, &mut rows, &section, entity, pool);
        }
        add_material_rows(cx, &mut rows, entity);
        self.bones.add_rows(cx, &mut rows);
        rows.finish(&self.search)
    }

    fn show_effect(&self, cx: &mut EditorContext) {
        let rows = cx.list_effect_rows(&self.search);
        let rows = cx.show_rows(LIST, rows);
        let Some(effect) = cx.effect.as_ref() else {
            return;
        };
        let note = match &effect.problem {
            Some(problem) => problem.clone(),
            None if effect.is_unsaved => cx.text("editor.effect.unsaved_note"),
            None => cx.text("editor.asset.particle"),
        };
        *cx.shell.view() = EditorDetails {
            title: file_name(&effect.path).to_owned(),
            note,
            search: self.search.clone(),
            rows,
            ..EditorDetails::default()
        };
    }

    fn scroll_to_added(&mut self, cx: &mut EditorContext) {
        const SHOWN_ROWS: usize = 4;
        let added = self.added.take();
        if let Some(place) =
            added.and_then(|name| cx.fields.shown_rows(LIST).place_of_section(name))
        {
            let pixels = ShownRows::pixels_of(place, SHOWN_ROWS);
            cx.shell.scroll_into_view(LIST, pixels.start, pixels.end);
        }
    }

    /// A list of the components that the entity can get.
    pub(crate) fn ask_for_component(cx: &mut EditorContext) {
        if cx.effect.is_some() {
            cx.ask_for_effect_part();
            return;
        }
        let world = cx.world();
        let entity = cx.selection.active();
        let Some(entity) = entity.filter(|entity| world.entities().is_alive(*entity)) else {
            return;
        };
        let present = world.pools_of(entity);
        let mut choices = Vec::new();
        for component in world.component_types() {
            let pool = world.pool_by_name(component.name);
            let is_addable = pool.is_some_and(|pool| {
                !pool.contains(entity) && is_edited_by_people(pool) && component.name != Name::NAME
            });
            if !is_addable {
                continue;
            }
            let mut held = present.iter().map(|pool| pool.info());
            let conflict = held.find(|held| {
                component.conflicting_components.contains(&held.name)
                    || held.conflicting_components.contains(&component.name)
            });
            let detail = conflict.map_or_else(
                || component.description.to_owned(),
                |held| cx.text_with("editor.details.conflicts", [("name", held.name.into())]),
            );
            let name = component.name;
            choices.push(DialogChoice {
                label: name.to_owned(),
                detail,
                tile: None,
                run: Box::new(move |cx, panels| panels.details.add_component(cx, name)),
            });
        }
        choices.sort_by(|a, b| a.label.cmp(&b.label));
        cx.open_dialog(Picker {
            title: cx.text("editor.dialog.add_component"),
            confirm: "editor.dialog.add",
            choices,
            clear: None,
        });
    }

    /// Adds the component, with what it needs, to every entity that is edited and lacks it.
    fn add_component(&mut self, cx: &mut EditorContext, name: &'static str) {
        let entities = cx.fields.edited_entities.clone();
        let added = cx.as_one_step(|cx| {
            let mut added = None;
            for uuid in entities {
                let world = cx.world();
                let entity = world.entities().find_by_uuid(uuid);
                let components = entity.map(|entity| list_with_required(world, entity, name));
                let Some(components) = components.filter(|components| !components.is_empty())
                else {
                    continue;
                };
                let params = json_object! {
                    "uuid": uuid.to_string(), "components": components.clone(),
                };
                if cx.invoke("entity_patch", &params).is_ok() {
                    added = Some(components);
                }
            }
            added
        });
        let Some(added) = added else {
            return;
        };
        let others = added.members().keys().filter(|other| *other != name);
        let names = others.fold(name.to_owned(), |names, other| format!("{names}, {other}"));
        cx.say_with("editor.status.added", [("name", names.into())]);
        self.set_search(cx, "");
        self.added = Some(name);
    }
}

fn open_prefab_of_selected(cx: &mut EditorContext) {
    let selected = cx.selection.active();
    let instance = selected.and_then(|entity| find_instance_of(cx.world(), entity));
    if let Some(prefab) = instance.map(|instance| instance.prefab.as_str().to_owned()) {
        cx.open_file_window(&prefab);
    }
}

impl Panel for Details {
    const SCREEN: &'static str = "engine://editor/ui/panels/details.ui.json";
    const PARENT: &'static str = "details";
    type View = EditorDetails;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.details_search", |details, cx, asked| {
            details.set_search(cx, &asked.text);
        }),
        ("editor.add_component", |_, cx, _| {
            Self::ask_for_component(cx);
        }),
        ("editor.open_prefab", |_, cx, _| open_prefab_of_selected(cx)),
    ];
    const FIELD_LIST: Option<&'static str> = Some(LIST);

    fn run_row_action(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        // A search shows every section open, so there is nothing to close until it is cleared.
        if let Some(section) = cx.answer_row(LIST, asked)
            && self.search.is_empty()
        {
            cx.layout.flip_section(&section);
        }
    }

    fn update(&mut self, cx: &mut EditorContext) {
        let active = cx.selection.active();
        if active != self.shown_entity {
            self.shown_entity = active;
            cx.shell.scroll_to_start(LIST);
        }
        let entities = cx.world().entities();
        let selected = cx.selection.all().iter().rev();
        let edited: Vec<Uuid> = selected
            .filter_map(|entity| entities.uuid(*entity))
            .collect();
        cx.fields.edited_entities = edited;
        if cx.effect.is_some() {
            self.show_effect(cx);
            return;
        }

        let search = self.search.clone();
        let world = cx.world();
        let Some(entity) = active.filter(|active| world.entities().is_alive(*active)) else {
            cx.show_rows(LIST, Vec::new());
            *cx.shell.view() = EditorDetails {
                title: cx.shell.text("editor.details.nothing_selected"),
                note: cx.shell.text("editor.details.select_hint"),
                search,
                ..EditorDetails::default()
            };
            return;
        };

        let mut title = entity_label(world, entity);
        let count = cx.selection.all().len();
        if count > 1 {
            let values = [("name", title.into()), ("count", count.into())];
            title = cx.text_with("editor.details.several_selected", values);
        }
        let uuid = world.entities().expect_uuid(entity);
        if cx.runtime().scene_edits().find(uuid).is_some() {
            title.push_str(UNSAVED_MARK);
        }
        let mut note = Self::describe_note(cx, entity);
        let can_open_prefab = find_instance_of(world, entity).is_some();
        self.bones.inspect(cx, entity);
        let rows = self.list_rows(cx, entity);
        let rows = cx.show_rows(LIST, rows);
        if rows.is_empty() && !search.is_empty() {
            let search = [("search", search.as_str().into())];
            note = cx.text_with("editor.details.nothing_found", search);
        }
        *cx.shell.view() = EditorDetails {
            title,
            note,
            can_add: true,
            can_open_prefab,
            search,
            rows,
        };
        self.scroll_to_added(cx);
    }
}
