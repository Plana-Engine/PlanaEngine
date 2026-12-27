//! The Details page: the components of the selected entity. An edit goes to every selected one.

use plana_agent::EditSource;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::uuid::Uuid;
use plana_ui::resources::UiRequestedAction;
use plana_world::components::{Name, Transform};
use plana_world::entity::EntityId;
use plana_world::pool::AnyPool;
use plana_world::prefab::Prefab;
use plana_world::prefab::authoring::find_instance_of;
use plana_world::scene::edits::EditKind;
use plana_world::world::World;
use plana_world::{Reflect, Resource};

use crate::context::EditorContext;
use crate::dialogs::{DialogChoice, Picker};
use crate::entity_notes::list_entity_notes;
use crate::fields::{
    EditorFieldItem, FieldOwner, FieldRow, FieldRows, RowSource, Section, Sections, ShownRows,
    is_shown,
};
use crate::names::{UNSAVED_MARK, entity_label, file_name, space_words};
use crate::panel::{Panel, PanelAction};

const LIST: &str = "inspector_rows";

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
    rows: ShownRows,
    shown_entity: Option<EntityId>,
    /// A component that was added, to scroll to.
    added: Option<&'static str>,
}

/// False for a component that only holds what the running game computes; agents read that with `entity_inspect`.
fn is_edited_by_people(pool: &dyn AnyPool) -> bool {
    let fields = &pool.info().fields;
    pool.is_editable() && (fields.is_empty() || fields.iter().any(is_shown))
}

/// What the component held before anyone changed the entity: the prefab's values, or else the defaults.
fn read_start_values(world: &World, entity: EntityId, pool: &dyn AnyPool) -> Json {
    let mut values = pool.default_json();
    let of_prefab = || {
        let instance = find_instance_of(world, entity)?;
        let template = world.prefabs.find(&instance.prefab)?;
        let mut parts = template.entities.iter();
        let part = parts.find(|part| Some(part.uuid) == instance.local_uuid)?;
        let root = world.entities().uuid(instance.root)?;
        Some(template.instance_components(world, root, part))
    };
    if let Some(components) = of_prefab() {
        for (key, value) in components.get(pool.info().name).members() {
            values.set(key, value.clone());
        }
    }
    values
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

    fn list_component_rows(
        &self,
        cx: &EditorContext,
        entity: EntityId,
    ) -> (Vec<EditorFieldItem>, ShownRows) {
        let world = cx.world();
        let uuid = world.entities().uuid(entity).unwrap_or_default();
        let mut rows = FieldRows::new(Sections {
            flipped: &cx.layout.flipped_sections,
            shows_all: !self.search.is_empty(),
        });
        // Where the entity is comes first, then the others by name.
        let mut pools = world.pools_of(entity);
        pools.sort_by_key(|pool| pool.info().name != Transform::NAME);
        for pool in pools.into_iter().filter(|pool| is_edited_by_people(*pool)) {
            let info = pool.info();
            let section = Section {
                name: info.name,
                label: space_words(info.name),
                owner: FieldOwner::Component {
                    entity: uuid,
                    name: info.name,
                },
                path: &[],
                is_removable: info.name != Name::NAME,
            };
            let first = rows.len();
            let values = cx.read_owner(&section.owner).unwrap_or_default();
            rows.add_section(&section, info, &values);
            let start_values = read_start_values(world, entity, pool);
            for row in rows.since(first) {
                row.offer_reset(&start_values);
                cx.show_link(row);
                mark_unsaved(cx, row);
            }
        }
        rows.finish(&self.search)
    }

    fn scroll_to_added(&mut self, cx: &mut EditorContext) {
        const SHOWN_ROWS: usize = 4;
        let added = self.added.take();
        if let Some(place) = added.and_then(|name| self.rows.place_of_section(name)) {
            let pixels = ShownRows::pixels_of(place, SHOWN_ROWS);
            cx.shell.scroll_into_view(LIST, pixels.start, pixels.end);
        }
    }

    /// A list of the components that the entity can get.
    pub(crate) fn ask_for_component(cx: &mut EditorContext) {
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
                    "Uuid": uuid.to_string(), "Components": components.clone(),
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

fn mark_unsaved(cx: &EditorContext, row: &mut FieldRow) {
    let RowSource::Value(value) = &row.source else {
        return;
    };
    let FieldOwner::Component { entity, name } = value.owner else {
        return;
    };
    // Every field of a new entity is unsaved, which its title says once.
    let edits = cx.runtime().scene_edits().find(entity);
    let Some(edits) = edits.filter(|edits| edits.kind != EditKind::Spawned) else {
        return;
    };
    let is_name = name == Name::NAME;
    let is_unsaved = if is_name {
        edits.new_name().is_some()
    } else {
        let changed = edits.changed_fields.get(name);
        changed.is_some_and(|changed| changed.contains(value.field.key))
    };
    if !is_unsaved {
        return;
    }
    let last_editor = cx.commands.undo_stack().find_last_editor(
        cx.runtime(),
        entity,
        (!is_name).then_some(name),
        Some(value.field.key),
    );
    let (mark, tip) = if last_editor.is_some_and(EditSource::is_agent) {
        (" * AI", "editor.details.not_saved_by_ai")
    } else {
        (UNSAVED_MARK, "editor.details.not_saved")
    };
    let tip = cx.text_with(tip, [("tip", row.item.tip.as_str().into())]);
    row.mark_unsaved(mark, tip);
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
        ("editor.open_prefab", |_, _, _| {}),
    ];
    const FIELD_LIST: Option<&'static str> = Some(LIST);

    fn run_row_action(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        let Some(row) = self.rows.find(asked) else {
            return;
        };
        if let RowSource::Opener { section, .. } = row
            && asked.action.text() != "editor.field_remove"
        {
            // A search shows every section open, so there is nothing to close until it is cleared.
            if self.search.is_empty() {
                cx.layout.flip_section(section);
            }
        } else {
            cx.run_field_action(row, asked);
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

        let search = self.search.clone();
        let world = cx.world();
        let Some(entity) = active.filter(|active| world.entities().is_alive(*active)) else {
            self.rows = ShownRows::default();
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
        let uuid = world.entities().uuid(entity).unwrap_or_default();
        if cx.runtime().scene_edits().find(uuid).is_some() {
            title.push_str(UNSAVED_MARK);
        }
        let mut note = Self::describe_note(cx, entity);
        let can_open_prefab = find_instance_of(world, entity).is_some();
        let (items, rows) = self.list_component_rows(cx, entity);
        if rows.is_empty() && !search.is_empty() {
            let search = [("search", search.as_str().into())];
            note = cx.text_with("editor.details.nothing_found", search);
        }
        self.rows = rows;
        *cx.shell.view() = EditorDetails {
            title,
            note,
            can_add: true,
            can_open_prefab,
            search,
            rows: items,
        };
        self.scroll_to_added(cx);
    }
}
