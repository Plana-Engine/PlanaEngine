//! One value that a row shows: what it belongs to, how it reads and what a person's edit makes of it.

use std::fmt::Write as _;
use std::sync::Arc;

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::names::file_name;
use plana_core::reflect::{FieldInfo, FieldKind};
use plana_core::string_id::StringId;
use plana_core::ui_control::{UiControlValue, UiTextEdit};
use plana_core::uuid::Uuid;
use plana_ui::resources::UiRequestedAction;

use crate::context::EditorContext;
use crate::fields::numbers::{
    Limits, drag_number, key_step, number_value, parse_number, scale_number, show_number,
    slider_limits, split_unit, typed_limits, vector_size,
};
use crate::fields::{EditorFieldItem, row_file};
use crate::names::space_words;

/// What an edit goes to.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub enum FieldOwner {
    Component {
        entity: Uuid,
        name: &'static str,
    },
    /// By its name.
    Tuning(&'static str),
    /// By its path.
    Material(String),
    /// An object of the particle effect in the file `effect`, by the keys that lead to it in
    /// `plana_particles::patch::to_keyed`.
    EffectPart {
        effect: String,
        path: Vec<String>,
    },
}

/// How a row shows and edits a value.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ValueShape {
    /// By the kind of its field.
    #[default]
    Plain,
    /// `current` lists keys of [life, value], each value of the field's kind.
    LifeKeys,
    /// `current` lists the two ends between which every particle gets its own number.
    Range,
    /// This one of the two ends, for values that are no numbers.
    RangeEnd(usize),
}

/// A field of its owner, or a value inside one.
#[derive(Clone)]
pub struct FieldValue {
    pub owner: FieldOwner,
    /// Where the value is in the owner's JSON, outermost key first; an element of a list by its place.
    pub path: Vec<String>,
    pub field: &'static FieldInfo,
    pub shape: ValueShape,
    /// What it starts from while the optional field `is_unset`.
    pub current: Json,
    /// Only the row's tick sets it.
    pub is_unset: bool,
    /// What the field starts from, while it holds something else.
    pub start: Option<Json>,
    /// The files that a list offers for the path that the field holds.
    pub files: Option<Arc<[String]>>,
}

/// Why a typed value was not taken as it stands.
#[derive(Clone, Debug, PartialEq)]
pub enum ValueNotice {
    NotANumber,
    NotJson,
    NotAColor,
    MostKeys(usize),
    AtLeast(f64),
    AtMost(f64),
    Rounded,
    /// The typed names that are no keys.
    UnknownKeys(String),
}

impl ValueNotice {
    pub(crate) fn show(&self, cx: &mut EditorContext) {
        match self {
            Self::NotANumber => cx.say("editor.value.not_a_number"),
            Self::NotJson => cx.say("editor.value.not_json"),
            Self::NotAColor => cx.say("editor.value.not_a_color"),
            Self::MostKeys(most) => {
                cx.say_with("editor.value.max_keys", [("high", (*most).into())]);
            }
            Self::AtLeast(low) => cx.say_with("editor.value.at_least", [("low", (*low).into())]),
            Self::AtMost(high) => cx.say_with("editor.value.at_most", [("high", (*high).into())]),
            Self::Rounded => cx.say("editor.value.rounded"),
            Self::UnknownKeys(names) => {
                cx.say_with(
                    "editor.value.unknown_keys",
                    [("names", names.as_str().into())],
                );
            }
        }
    }
}

/// Where the UI starts every drag of a slider without ends.
pub(crate) const RESTING_FRACTION: f32 = 0.5;

const AXES: [&str; 4] = [
    "editor.field_x",
    "editor.field_y",
    "editor.field_z",
    "editor.field_w",
];
const AXIS_DRAGS: [&str; 4] = [
    "editor.field_drag_x",
    "editor.field_drag_y",
    "editor.field_drag_z",
    "editor.field_drag_w",
];

fn axis_of(action: StringId) -> Option<usize> {
    AXES.iter().position(|axis| *axis == action.text())
}
fn dragged_axis_of(action: StringId) -> Option<usize> {
    AXIS_DRAGS.iter().position(|axis| *axis == action.text())
}
/// The name of a number, or the bar before one number of a vector, dragged sideways.
pub(crate) fn is_number_drag(action: StringId) -> bool {
    action.text() == "editor.field_drag" || dragged_axis_of(action).is_some()
}

/// A field's name without its group, which stands in a row of its own.
pub(crate) fn name_in_group(field: &FieldInfo) -> &'static str {
    field
        .key
        .split_once('.')
        .map_or(field.key, |(_, name)| name)
}

/// A file by its name alone, because a list is too narrow for paths; two files of one name keep theirs.
fn show_option(options: &[&str], option: &str) -> String {
    fn name_of(path: &str) -> &str {
        if path.contains("://") {
            file_name(path)
        } else {
            path
        }
    }
    let alike = options
        .iter()
        .filter(|other| name_of(other) == name_of(option));
    let shown = if alike.count() > 1 {
        option
    } else {
        name_of(option)
    };
    shown.to_owned()
}

impl FieldValue {
    /// `values` is the JSON of what holds the field.
    pub fn read(
        owner: FieldOwner,
        path_above: &[String],
        field: &'static FieldInfo,
        values: &Json,
    ) -> Self {
        let mut path = path_above.to_vec();
        path.push(field.key.to_owned());
        let held = &values[field.key];
        let start_of_unset = field.value_when_set.as_ref().filter(|_| held.is_null());
        Self {
            owner,
            path,
            field,
            shape: ValueShape::Plain,
            current: start_of_unset.unwrap_or(held).clone(),
            is_unset: start_of_unset.is_some(),
            start: None,
            files: None,
        }
    }

    /// Both are the same field of the same thing, whatever it holds.
    pub fn is_same_field(&self, other: &Self) -> bool {
        self.owner == other.owner && self.path == other.path
    }
    pub(crate) fn is_color(&self) -> bool {
        self.field.flags.linear_color
    }
    /// A click on its row opens the value editor.
    pub(crate) fn opens_editor(&self) -> bool {
        self.is_color() || self.shape == ValueShape::LifeKeys
    }
    /// No slider can span what an effect may hold here, so a drag multiplies the value that it began with.
    pub(crate) fn slides_endlessly(&self) -> bool {
        const WIDEST_SPAN: f64 = 1000.0;
        let is_wide = || {
            let limits = slider_limits(self.field);
            limits.is_none_or(|limits| limits.high - limits.low > WIDEST_SPAN)
        };
        let is_wide_number =
            self.shape == ValueShape::Plain && self.field.kind.is_number() && is_wide();
        matches!(self.owner, FieldOwner::EffectPart { .. })
            && (self.shape == ValueShape::Range || is_wide_number)
    }
    /// The value after a slider without ends was dragged by this part of its length.
    pub(crate) fn scale(&self, moved: f32) -> Option<Json> {
        let scale = |start: &Json| scale_number(self.field, start, moved);
        if self.shape != ValueShape::Range {
            return scale(&self.current);
        }
        // An end at 0 stays there while the other one grows, so the ends never pass each other.
        let [low, high] = self.current.elements() else {
            return None;
        };
        let is_zero = |end: &Json| end.as_f64() == Some(0.0);
        let scale_end = |end: &Json, other: &Json| {
            if is_zero(end) && !is_zero(other) {
                Some(end.clone())
            } else {
                scale(end)
            }
        };
        Some(Json::Array(vec![
            scale_end(low, high)?,
            scale_end(high, low)?,
        ]))
    }

    /// The JSON of the field in its owner's file.
    pub(crate) fn held(&self) -> Json {
        if self.is_unset {
            Json::Null
        } else {
            self.current.clone()
        }
    }

    pub(crate) fn describe(&self) -> EditorFieldItem {
        let field = self.field;
        let name = name_in_group(field);
        let mut item = EditorFieldItem {
            label: space_words(name),
            tip: if field.description.is_empty() {
                field.key.to_owned()
            } else {
                format!("{name}: {}", field.description)
            },
            is_optional: field.value_when_set.is_some(),
            is_set: !self.is_unset,
            ..EditorFieldItem::default()
        };
        if self.is_unset {
            item.label_style = StringId::new("editor_muted");
        }
        if self.shape == ValueShape::Range {
            self.describe_vector(2, &mut item);
            item.template = row_file("spread");
            item.fraction = RESTING_FRACTION;
            item.tip.push_str(" (random between the two)");
            return item;
        }
        if self.shape == ValueShape::LifeKeys {
            item.template = row_file("life_keys");
            item.tip
                .push_str(" (over the particle's life; click to edit)");
            return item;
        }
        if let Some(files) = &self.files {
            self.describe_file(files, &mut item);
            return item;
        }
        let size = vector_size(field.kind);
        let text = || self.current.as_str().unwrap_or_default().to_owned();
        match field.kind {
            _ if size > 0 => self.describe_vector(size, &mut item),
            FieldKind::Bool => {
                item.template = row_file("bool");
                item.checked = self.current.as_bool() == Some(true);
            }
            FieldKind::Enum => {
                item.template = row_file("enum");
                item.value = text();
                let options = &field.enum_names;
                let shown = options.iter().map(|option| show_option(options, option));
                item.options = shown.collect();
                let place = options.iter().position(|option| *option == item.value);
                item.selected = place.unwrap_or(0) as u32;
                if item.value.contains("://") {
                    write!(item.tip, "\n{}", item.value).expect("a String takes all text");
                }
            }
            FieldKind::EntityRef => {
                item.template = row_file("pick");
                item.checked = true;
            }
            FieldKind::Array | FieldKind::Object => item.value = self.current.to_compact_text(),
            kind if kind.is_number() => {
                item.value = show_number(&self.current);
                (item.label, item.unit) = split_unit(name);
                if self.slides_endlessly() {
                    item.template = row_file("range");
                    item.endless = true;
                    item.fraction = RESTING_FRACTION;
                } else if let Some(limits) = slider_limits(field) {
                    item.template = row_file("range");
                    item.fraction = limits.fraction_of(self.current.as_f64().unwrap_or(0.0));
                }
            }
            _ => item.value = text(),
        }
        if let ValueShape::RangeEnd(end) = self.shape {
            item.label.push_str(if end == 0 { " from" } else { " to" });
        }
        item
    }
    /// The first option takes the file away. One that is not offered shows all the same, because the field holds it.
    fn describe_file(&self, files: &[String], item: &mut EditorFieldItem) {
        let held = self.current.as_str().unwrap_or_default();
        item.template = row_file("enum");
        held.clone_into(&mut item.value);
        let mut options: Vec<&str> = std::iter::once("")
            .chain(files.iter().map(String::as_str))
            .collect();
        let place = options.iter().position(|option| *option == held);
        item.selected = place.unwrap_or(options.len()) as u32;
        if place.is_none() {
            options.push(held);
        }
        let shown = options.iter().map(|option| show_option(&options, option));
        item.options = shown.collect();
        if !held.is_empty() {
            write!(item.tip, "\n{held}").expect("a String takes all text");
        }
    }
    fn describe_vector(&self, size: usize, item: &mut EditorFieldItem) {
        let is_color = self.is_color();
        // The narrow fields of a vector have no room for the unit.
        let (name, unit) = split_unit(name_in_group(self.field));
        if !unit.is_empty() {
            item.label = format!("{name} ({unit})");
        }
        item.template = if is_color {
            row_file("color")
        } else {
            row_file(&format!("vector{size}"))
        };
        item.checked = is_color && size == 4;
        let parts = [&mut item.x, &mut item.y, &mut item.z, &mut item.w];
        for (part, number) in parts.into_iter().take(size).zip(self.current.elements()) {
            *part = show_number(number);
        }
    }

    /// What there is to say about a text that the person typed.
    pub(crate) fn check_typed(&self, asked: &UiRequestedAction) -> Option<ValueNotice> {
        let is_axis = axis_of(asked.action).is_some();
        let is_typed = is_axis || asked.action.text() == "editor.field_text";
        let goes_on = matches!(
            asked.value,
            UiControlValue::TextEdit(UiTextEdit::Typed | UiTextEdit::PastedNoText)
        );
        if self.is_unset || !is_typed || goes_on {
            return None;
        }
        if !is_axis && !self.field.kind.is_number() {
            let is_listed = matches!(self.field.kind, FieldKind::Array | FieldKind::Object);
            let is_wrong = is_listed && Json::parse(asked.text.as_bytes()).is_err();
            return is_wrong.then_some(ValueNotice::NotJson);
        }
        let Some(number) = parse_number(&asked.text) else {
            return Some(ValueNotice::NotANumber);
        };
        if is_axis {
            return None;
        }
        let Some(taken) = number_value(self.field, number) else {
            let Limits { low, high } = typed_limits(self.field);
            return Some(if number < low {
                ValueNotice::AtLeast(low)
            } else {
                ValueNotice::AtMost(high)
            });
        };
        let is_rounded = taken.as_f64() != Some(number);
        is_rounded.then_some(ValueNotice::Rounded)
    }

    /// Up and Down in a number's field change it by one step: the same as typing that number and Enter.
    pub(crate) fn step_by_keys(&self, asked: &UiRequestedAction) -> Option<UiRequestedAction> {
        let field = self.field;
        if self.is_unset || !(field.kind.is_number() || vector_size(field.kind) > 0) {
            return None;
        }
        let step = match asked.value {
            UiControlValue::TextEdit(UiTextEdit::Above) => key_step(field),
            UiControlValue::TextEdit(UiTextEdit::Below) => -key_step(field),
            _ => return None,
        };
        let number = parse_number(&asked.text)? + step;
        let Limits { low, high } = typed_limits(field);
        Some(UiRequestedAction {
            text: ((number.clamp(low, high) * 1e4).round() / 1e4).to_string(),
            value: UiControlValue::TextEdit(UiTextEdit::Submitted),
            ..asked.clone()
        })
    }

    /// The new value that the action wants. A text field gives its text when the typing ends, and a text that is no
    /// value of the field's kind gives nothing.
    pub fn read_edit(&self, asked: &UiRequestedAction) -> Option<Json> {
        let field = self.field;
        let is_checked = asked.value == UiControlValue::Checked(true);
        if asked.action.text() == "editor.field_set" {
            return Some(if is_checked {
                self.current.clone()
            } else {
                Json::Null
            });
        }
        if self.is_unset {
            return None;
        }
        match asked.action.text() {
            "editor.field_bool" => Some(Json::from(is_checked)),
            "editor.field_slider" => {
                let UiControlValue::Slider(place) = asked.value else {
                    return None;
                };
                let number = slider_limits(field)?.number_at(place);
                number_value(field, number)
            }
            "editor.field_enum" => {
                let UiControlValue::Option(option) = asked.value else {
                    return None;
                };
                let option = option as usize;
                if let Some(files) = &self.files {
                    return match option.checked_sub(1) {
                        Some(place) => files.get(place).map(|file| Json::from(file.as_str())),
                        None => Some(Json::from("")),
                    };
                }
                Some(Json::from(*field.enum_names.get(option)?))
            }
            "editor.field_text" if asked.value.ends_text_edit() => self.read_text(&asked.text),
            _ if asked.value.ends_text_edit() => {
                let part = axis_of(asked.action)?;
                let number = parse_number(&asked.text)?;
                let shown = show_number(self.current.elements().get(part)?);
                (asked.text != shown).then(|| self.with_part(part, number))
            }
            _ => None,
        }
    }
    fn read_text(&self, text: &str) -> Option<Json> {
        match self.field.kind {
            // Rounded for the row, it must not replace the exact number.
            kind if kind.is_number() => {
                let is_new = text != show_number(&self.current);
                number_value(self.field, parse_number(text).filter(|_| is_new)?)
            }
            FieldKind::String | FieldKind::StringId => Some(Json::from(text)),
            FieldKind::Array | FieldKind::Object => Json::parse(text.as_bytes()).ok(),
            _ => None,
        }
    }
    fn with_part(&self, part: usize, number: f64) -> Json {
        let mut changed = self.current.clone();
        changed[part] = Json::from(number);
        // The end that was not typed follows when the other one passes it.
        if self.shape == ValueShape::Range && changed[0].as_f64() > changed[1].as_f64() {
            changed[1 - part] = Json::from(number);
        }
        changed
    }

    /// The value after a drag that began at `self`; `None` for a field that is no number.
    pub(crate) fn read_drag(&self, asked: &UiRequestedAction) -> Option<Json> {
        let field = self.field;
        let UiControlValue::Slider(slider) = asked.value else {
            return None;
        };
        let Some(part) = dragged_axis_of(asked.action) else {
            let limits = typed_limits(field);
            let number = drag_number(field, self.current.as_f64()?, slider);
            return field
                .kind
                .is_number()
                .then(|| number_value(field, number.clamp(limits.low, limits.high)))
                .flatten();
        };
        let start = self.current.elements().get(part)?.as_f64()?;
        (vector_size(field.kind) > 0)
            .then(|| self.with_part(part, drag_number(field, start, slider)))
    }

    /// `edited` with null for every number that it leaves alone, which `entity_patch` reads as "as it is": typing X
    /// leaves every entity its own Y and Z.
    pub(crate) fn keep_other_numbers(&self, mut edited: Json) -> Json {
        for (part, before) in self.current.elements().iter().enumerate() {
            if edited.elements().get(part) == Some(before) {
                edited[part] = Json::Null;
            }
        }
        edited
    }
}

pub(crate) fn read_at<'a>(values: &'a Json, path: &[String]) -> &'a Json {
    path.iter().fold(values, |values, key| {
        let element = key
            .parse()
            .ok()
            .and_then(|place: usize| values.elements().get(place));
        element.unwrap_or_else(|| &values[key])
    })
}

/// What `tuning_patch` takes to set the value at `path`; `live` is the tuning's JSON now.
pub(crate) fn make_tuning_patch(live: &Json, path: &[String], value: Json) -> Json {
    let mut patch = json_object! {};
    if let Some(first) = path.first() {
        patch.set(first, live[first].clone());
    }
    let mut place = &mut patch;
    for key in path {
        let index = key
            .parse::<usize>()
            .ok()
            .filter(|index| *index < place.elements().len());
        place = match index {
            Some(index) => &mut place[index],
            None => &mut place[key],
        };
    }
    *place = value;
    patch
}
