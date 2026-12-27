//! The rows that Details shows of an open effect: emitters are sections, and their modules groups.

use plana_core::json::Json;

use super::OpenEffect;
use super::values::{find_section, read_shown};
use crate::context::EditorContext;
use crate::fields::{
    FieldButton, FieldOwner, FieldRow, FieldRows, FieldValue, Level, Sections, ValueShape,
};

/// The path of a part of the effect, by its keys.
pub(super) fn part(keys: &[&str]) -> Vec<String> {
    keys.iter().map(|key| (*key).to_owned()).collect()
}

struct EffectRows<'a, 'cx> {
    cx: &'a EditorContext<'cx>,
    effect: &'a OpenEffect,
    rows: FieldRows<'a>,
}

impl EffectRows<'_, '_> {
    fn owner(&self, path: &[&str]) -> FieldOwner {
        FieldOwner::EffectPart {
            effect: self.effect.path.clone(),
            path: part(path),
        }
    }

    fn add_buttons(&mut self) {
        let record = self.cx.describe_effect_recording();
        let text = |key| self.cx.text(key);
        let mut buttons = vec![
            (FieldButton::Play, text("editor.effect.play")),
            (FieldButton::Record, record),
            (FieldButton::Add, text("editor.effect.add_emitter")),
        ];
        if self.effect.is_unsaved {
            buttons.push((FieldButton::Reset, text("editor.effect.reset")));
        }
        for (button, label) in buttons {
            self.rows.add_button(self.owner(&[]), button, label);
        }
    }

    fn add_values(&mut self, path: &[&str]) {
        let Some(values) = self.effect.read_part(&part(path)) else {
            return;
        };
        let Some(section) = find_section(&part(path), &values) else {
            return;
        };
        for field in &section.fields {
            let written = values.get(field.info.key);
            let mut add = |shape, own_path: Vec<String>| {
                let value = FieldValue {
                    owner: self.owner(path),
                    path: own_path,
                    field: &field.info,
                    shape,
                    current: read_shown(&field.info, shape, written),
                    is_unset: false,
                    start: None,
                    files: field.is_texture.then(|| self.effect.textures.clone()),
                };
                let dragged = self.cx.drag.find_scale_fraction(&value);
                self.rows.add_value(value);
                if let (Some(item), Some(fraction)) = (self.rows.last_item(), dragged) {
                    item.fraction = fraction;
                }
            };
            let key = field.info.key.to_owned();
            if field.shape == ValueShape::Range && field.info.flags.linear_color {
                for end in 0..2 {
                    add(
                        ValueShape::RangeEnd(end),
                        vec![key.clone(), end.to_string()],
                    );
                }
            } else {
                add(field.shape, vec![key]);
            }
        }
    }

    /// `values` holds the modules by their types, and may hold other values too.
    fn add_modules(&mut self, emitter: &str, list: &str, values: &Json) {
        for (name, module) in values.members() {
            let path = ["Emitters", emitter, list, name];
            if find_section(&part(&path), module).is_none() {
                continue;
            }
            let group = format!("{emitter}/{list}/{name}");
            let is_open = self.rows.add_group(group, name.clone(), false);
            self.rows.offer_removal(self.owner(&path));
            if is_open {
                self.add_values(&path);
            }
        }
    }

    fn add_emitter(&mut self, name: &str) {
        let emitter = self.effect.emitter(name);
        let is_open =
            self.rows
                .add_opener(Level::Section, format!("Emitter/{name}"), name.to_owned());
        if self.effect.emitter_names().count() > 1 {
            self.rows.offer_removal(self.owner(&["Emitters", name]));
        }
        if !is_open {
            return;
        }
        self.add_values(&["Emitters", name]);
        if self
            .rows
            .add_group(format!("{name}/spawn"), "Spawn".to_owned(), false)
        {
            self.add_values(&["Emitters", name, "Spawn"]);
        }
        self.add_modules(name, "Init", emitter.get("Init"));
        self.add_modules(name, "Update", emitter.get("Update"));
        let render = emitter.get("Render");
        let label = format!("Render: {}", render.str_or("Type", ""));
        if self.rows.add_group(format!("{name}/render"), label, false) {
            self.add_values(&["Emitters", name, "Render"]);
        }
        self.add_modules(name, "Render", render);
        let label = self
            .cx
            .text_with("editor.effect.add_module", [("name", name.into())]);
        self.rows
            .add_button(self.owner(&["Emitters", name]), FieldButton::Add, label);
    }
}

pub(super) fn list_effect_rows(
    cx: &EditorContext,
    effect: &OpenEffect,
    search: &str,
) -> Vec<FieldRow> {
    let mut rows = EffectRows {
        cx,
        effect,
        rows: FieldRows::new(Sections {
            flipped: &cx.layout.flipped_sections,
            shows_all: !search.is_empty(),
        }),
    };
    rows.add_buttons();
    match &effect.selected_emitter {
        Some(only) => rows.add_emitter(only),
        None => effect
            .emitter_names()
            .for_each(|name| rows.add_emitter(name)),
    }
    rows.rows.finish(search)
}
