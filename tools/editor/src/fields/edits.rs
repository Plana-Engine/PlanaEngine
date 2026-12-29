//! What a person does to a row of any list of fields.

use std::collections::HashMap;

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Quat;
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue as _, TypeInfo};
use plana_core::ui_control::UiControlValue;
use plana_core::uuid::Uuid;
use plana_ui::resources::UiRequestedAction;

use crate::component_rows::read_start_values;
use crate::context::{EditorContext, Window};
use crate::entity_links::LinkField;
use crate::fields::EditorFieldItem;
use crate::fields::rows::{FieldButton, FieldRow, RowSource, ShownRows};
use crate::fields::value::{FieldOwner, FieldValue, is_number_drag, make_tuning_patch};
use crate::material_rows::read_material_look;
use crate::panels::{details, environment_mixer, project_settings};
use crate::play::PlayState;
use crate::value_drawings::draw_previews;

/// What the rows of all panels share.
#[derive(Default)]
pub struct FieldEditing {
    /// Those that Details shows, the one it shows first. An edit goes to all of them, also when the selection has
    /// changed since the rows were made.
    pub edited_entities: Vec<Uuid>,
    pub typed_angles: TypedAngles,
    /// By the name of the list.
    shown_rows: HashMap<&'static str, ShownRows>,
}

impl FieldEditing {
    pub(crate) fn shown_rows(&self, list: &str) -> &ShownRows {
        static NONE: ShownRows = ShownRows::NONE;
        self.shown_rows.get(list).unwrap_or(&NONE)
    }
}

/// The angles that a person typed into rotations. A rotation alone reads back as other angles that mean the same (100,
/// 0, 0 as 80, 180, 180), so these show for as long as the rotation is still theirs.
#[derive(Default)]
pub struct TypedAngles(HashMap<(FieldOwner, &'static str), Json>);

impl TypedAngles {
    /// `typed` has null for an angle that stays.
    fn remember(&mut self, value: &FieldValue, typed: &Json) {
        if value.field.kind != FieldKind::Quat {
            return;
        }
        let parts = typed.elements().iter().zip(value.current.elements());
        let angles = parts.map(|(typed, held)| if typed.is_null() { held } else { typed });
        let place = (value.owner.clone(), value.field.key);
        self.0.insert(place, Json::Array(angles.cloned().collect()));
    }
    /// Puts them into the owner's JSON.
    pub fn show(&self, owner: &FieldOwner, info: &TypeInfo, values: &mut Json) {
        const SAME_ROTATION_DOT: f32 = 0.999_999_9;
        let rotations = info.fields.iter();
        for field in rotations.filter(|field| field.kind == FieldKind::Quat) {
            let place = (owner.clone(), field.key);
            let Some(typed) = self.0.get(&place) else {
                continue;
            };
            let read = |angles: &Json| Quat::from_json(angles, FieldFilter::All).ok();
            let both = read(typed).zip(read(&values[field.key]));
            if both.is_some_and(|(typed, held)| typed.dot(held).abs() > SAME_ROTATION_DOT) {
                values.set(field.key, typed.clone());
            }
        }
    }
}

impl EditorContext<'_> {
    /// Makes these the rows of the list, and returns what it shows of them.
    pub(crate) fn show_rows(
        &mut self,
        list: &'static str,
        mut rows: Vec<FieldRow>,
    ) -> Vec<EditorFieldItem> {
        draw_previews(self.shell, list, &mut rows);
        let rows = rows.into_iter().map(|row| (row.item, row.source));
        let (items, sources) = rows.unzip();
        self.fields.shown_rows.insert(list, ShownRows(sources));
        items
    }
    /// The list that the value editor works for.
    pub(crate) fn front_field_list(&self) -> &'static str {
        if self.desk.open_window == Some(Window::ProjectSettings) {
            project_settings::LIST
        } else if self.shell.is_page_selected("details", "env_mixer") {
            environment_mixer::LIST
        } else {
            details::LIST
        }
    }

    /// Does what a row of the list was asked for. Returns the section that the person opens or closes with it: its panel
    /// knows which are open.
    pub(crate) fn answer_row(&mut self, list: &str, asked: &UiRequestedAction) -> Option<String> {
        match self.fields.shown_rows(list).find(asked)?.clone() {
            RowSource::Opener {
                removes, section, ..
            } => {
                if asked.action.text() != "editor.field_remove" {
                    return Some(section);
                }
                self.remove_owner(&removes?);
            }
            RowSource::Button { owner, button } => self.run_field_button(&owner, button),
            RowSource::Value(value) => self.run_value_action(&value, asked),
            RowSource::Keys(keys) => self.type_keys(&keys, asked),
            RowSource::Bone(bone) => {
                self.later(move |cx, panels| panels.details.bones.pick_joint(cx, bone));
            }
            RowSource::Heading => {}
        }
        None
    }

    fn run_value_action(&mut self, value: &FieldValue, asked: &UiRequestedAction) {
        match asked.action.text() {
            "editor.field_reset" => self.edit_field(value, false, |_, edited| edited.start.clone()),
            "editor.field_pick" => self.pick_link(value, false),
            "editor.field_pick_in_viewport" => self.pick_link(value, true),
            "editor.field_open" => {
                if !value.is_unset {
                    let value = value.clone();
                    self.later(move |_, panels| panels.value_editor.toggle(&value));
                }
            }
            "editor.field_drop" => self.drop_on_field(value, &asked.text),
            _ => self.change_field(value, asked),
        }
    }

    fn change_field(&mut self, value: &FieldValue, asked: &UiRequestedAction) {
        let stepped = value.step_by_keys(asked);
        if let Some(stepped) = &stepped {
            self.shell.retype(&stepped.text);
        }
        let asked = stepped.as_ref().unwrap_or(asked);
        if let Some(notice) = value.check_typed(asked) {
            notice.show(self);
        }
        let is_drag = is_number_drag(asked.action);
        let by_pointer = is_drag || asked.action.text() == "editor.field_slider";
        self.edit_field(value, by_pointer, |cx, edited| {
            let changed = if is_drag {
                cx.read_field_drag(edited, asked)
            } else {
                cx.read_field_edit(edited, asked)
            };
            let is_vector = edited.current.is_array() && edited.field.kind != FieldKind::Array;
            let is_component = matches!(edited.owner, FieldOwner::Component { .. });
            changed.map(|changed| {
                if is_vector && is_component && changed.is_array() && changed != edited.current {
                    edited.keep_other_numbers(changed)
                } else {
                    changed
                }
            })
        });
    }
    fn read_field_edit(&mut self, edited: &FieldValue, asked: &UiRequestedAction) -> Option<Json> {
        match asked.value {
            UiControlValue::Slider(fraction) if edited.slides_endlessly() => {
                self.drag.scale(edited, fraction)
            }
            _ => edited.read_edit(asked),
        }
    }
    /// A drag counts from the value that each entity had when it began.
    fn read_field_drag(&mut self, edited: &FieldValue, asked: &UiRequestedAction) -> Option<Json> {
        if edited.is_unset {
            return None;
        }
        let entity = match edited.owner {
            FieldOwner::Component { entity, .. } => Some(entity),
            FieldOwner::Tuning(_) | FieldOwner::Material(_) | FieldOwner::EffectPart { .. } => None,
        };
        let start = self.drag.starts.entry(entity);
        let start = start.or_insert_with(|| edited.current.clone()).clone();
        let started = FieldValue {
            current: start,
            ..edited.clone()
        };
        started.read_drag(asked)
    }

    /// Edits the field on every entity that is edited, as one undo step. `read_edit` gives the new value from the one
    /// that an entity has.
    pub(crate) fn edit_field(
        &mut self,
        value: &FieldValue,
        by_pointer: bool,
        read_edit: impl Fn(&mut Self, &FieldValue) -> Option<Json>,
    ) {
        let mut edits = Vec::new();
        let mut held = Vec::new();
        for edited in self.list_edited(value) {
            held.push(match &edited.owner {
                FieldOwner::Component { entity, .. } => entity.to_string(),
                FieldOwner::Tuning(name) => (*name).to_owned(),
                FieldOwner::Material(path) => path.clone(),
                FieldOwner::EffectPart { effect, .. } => effect.clone(),
            });
            let changed = read_edit(self, &edited);
            if let Some(changed) = changed.filter(|changed| *changed != edited.held()) {
                edits.push((edited, changed));
            }
        }
        if edits.is_empty() || (by_pointer && self.drag.is_cancelled()) {
            return;
        }
        if by_pointer {
            self.begin_pointer_drag(held);
        }
        self.as_one_step(|cx| {
            for (edited, changed) in &edits {
                cx.write_field(edited, changed);
            }
        });
    }

    /// The field on each entity that Details edits, or alone when it is not one of theirs.
    pub(crate) fn list_edited(&self, value: &FieldValue) -> Vec<FieldValue> {
        let mut edited = vec![value.clone()];
        let FieldOwner::Component { entity, name } = value.owner else {
            return edited;
        };
        let Some((first, others)) = self.fields.edited_entities.split_first() else {
            return edited;
        };
        if entity != *first {
            return edited;
        }
        for &other in others {
            let owner = FieldOwner::Component {
                entity: other,
                name,
            };
            if let Some(values) = self.read_owner(&owner) {
                let start = value.start.as_ref();
                edited.push(FieldValue {
                    start: start.and_then(|_| self.read_start_value(other, name, value.field.key)),
                    ..FieldValue::read(owner, &[], value.field, &values)
                });
            }
        }
        edited
    }

    /// What a reset gives the field of this entity.
    fn read_start_value(&self, entity: Uuid, component: &str, key: &str) -> Option<Json> {
        let world = self.world();
        let entity = world.entities().find_by_uuid(entity)?;
        let values = read_start_values(world, entity, world.pool_by_name(component)?);
        Some(values[key].clone())
    }

    /// The JSON of what the owner holds now; `None` when it is gone.
    pub(crate) fn read_owner(&self, owner: &FieldOwner) -> Option<Json> {
        let world = self.world();
        match owner {
            FieldOwner::Component { entity, name } => {
                let entity = world.entities().find_by_uuid(*entity)?;
                let pool = world.pool_by_name(name)?;
                let mut values = pool.read_json(entity, FieldFilter::Saved)?;
                let angles = &self.fields.typed_angles;
                angles.show(owner, pool.info(), &mut values);
                Some(values)
            }
            FieldOwner::Tuning(name) => {
                world.find_tuning(name)?;
                Some(world.tuning_to_json(name, FieldFilter::Saved))
            }
            FieldOwner::Material(path) => read_material_look(self.runtime(), path),
            FieldOwner::EffectPart { effect, path } => {
                let open = self.effect.as_ref();
                open.filter(|open| open.path == *effect)?.read_part(path)
            }
        }
    }

    fn write_field(&mut self, value: &FieldValue, changed: &Json) {
        match &value.owner {
            FieldOwner::Component { entity, name } => {
                self.fields.typed_angles.remember(value, changed);
                let mut fields = Json::object();
                fields.set(value.field.key, changed.clone());
                self.edit_component(*entity, name, &fields);
            }
            FieldOwner::Tuning(name) => self.edit_tuning(name, &value.path, changed.clone()),
            FieldOwner::Material(path) => {
                let mut patch = Json::object();
                patch.set(value.field.key, changed.clone());
                let params = json_object! { "path": path.as_str(), "patch": patch };
                self.run("material_patch", &params);
            }
            FieldOwner::EffectPart { path, .. } => self.write_effect_value(path, value, changed),
        }
    }
    pub(crate) fn edit_tuning(&mut self, name: &str, path: &[String], value: Json) {
        let live = self.world().tuning_to_json(name, FieldFilter::Saved);
        let patch = make_tuning_patch(&live, path, value);
        self.run(
            "tuning_patch",
            &json_object! { "domain": name, "patch": patch },
        );
    }

    fn remove_owner(&mut self, owner: &FieldOwner) {
        match owner {
            FieldOwner::Component { entity, name } => self.remove_component(*entity, name),
            FieldOwner::EffectPart { path, .. } => self.remove_effect_part(path),
            FieldOwner::Tuning(_) | FieldOwner::Material(_) => {}
        }
    }
    fn remove_component(&mut self, entity: Uuid, name: &str) {
        let edited = &self.fields.edited_entities;
        let entities = if edited.first() == Some(&entity) {
            edited.clone()
        } else {
            vec![entity]
        };
        self.as_one_step(|cx| {
            for entity in entities {
                let found = cx.world().entities().find_by_uuid(entity);
                let pool = cx.world().pool_by_name(name);
                if !pool
                    .zip(found)
                    .is_some_and(|(pool, found)| pool.contains(found))
                {
                    continue;
                }
                let params = json_object! {
                    "uuid": entity.to_string(),
                    "remove_components": vec![name],
                    "keep_world_transform": true,
                };
                if cx.invoke("entity_patch", &params).is_ok() {
                    cx.say_with("editor.status.removed", [("name", name.into())]);
                }
            }
        });
    }

    fn run_field_button(&mut self, owner: &FieldOwner, button: FieldButton) {
        match (owner, button) {
            (FieldOwner::Component { entity, name }, _) => {
                self.edit_component(*entity, name, &Json::object());
            }
            (FieldOwner::Tuning(name), FieldButton::Reset) => {
                self.run("tuning_reset", &json_object! { "domain": *name });
            }
            (FieldOwner::Tuning(name), _) => self.save_tuning(name),
            (FieldOwner::Material(path), FieldButton::Reset) => {
                self.run("material_reset", &json_object! { "path": path.as_str() });
            }
            (FieldOwner::Material(path), _) => self.save_material(path),
            (FieldOwner::EffectPart { path, .. }, button) => self.run_effect_button(path, button),
        }
    }

    /// A file from the content browser, or an entity from the Outliner by its UUID.
    fn drop_on_field(&mut self, value: &FieldValue, dropped: &str) {
        let field = value.field;
        let is_taken = if dropped.contains("://") {
            field.kind == FieldKind::String && field.key.ends_with("path")
        } else {
            field.kind == FieldKind::EntityRef
        };
        if is_taken {
            self.edit_field(value, false, |_, _| Some(Json::from(dropped)));
        } else {
            self.say_with(
                "editor.status.drop_not_taken",
                [("field", field.key.into())],
            );
        }
    }

    fn pick_link(&mut self, value: &FieldValue, in_viewport: bool) {
        let link = LinkField::of(&self.list_edited(value));
        if !in_viewport {
            self.desk.waiting_link = None;
            self.open_link_picker(link);
        } else if self.play_state() == PlayState::Playing {
            self.say("editor.status.pause_to_pick");
        } else {
            self.desk.waiting_link = link;
        }
    }
}
