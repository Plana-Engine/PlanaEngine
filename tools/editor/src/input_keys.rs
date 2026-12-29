//! Lists of keys as a person reads and types them, and the rows of the input bindings.

use plana_core::NamedEnum as _;
use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue as _, Reflect as _, TypeInfo};
use plana_core::string_id::StringId;
use plana_ui::resources::UiRequestedAction;
use plana_world::Resource as _;
use plana_world::input::actions::{
    FREE_FLY_CAMERA_INPUT_CONTEXT, GamepadCurveParams, InputAxis2dBinding, InputAxisBinding,
    InputBindingsParams, InputContextBindings, InputKeyList, UI_INPUT_CONTEXT,
};
use plana_world::input::prompts::{InputDeviceKind, InputPromptImage};

use crate::context::EditorContext;
use crate::fields::{
    EditorFieldItem, FieldOwner, FieldRows, FieldValue, Level, RowSource, ValueNotice, is_shown,
    read_at, row_file,
};

/// The keys of an action, an axis or a direction in the input bindings.
#[derive(Clone, Debug, PartialEq)]
pub struct KeyRow {
    /// Where the list is in the JSON of the bindings.
    pub path: Vec<String>,
    /// The names of the keys.
    pub current: Json,
}

/// "contexts" and the context's name.
const CONTEXT_DEPTH: usize = 2;

pub fn show_key(key: KeyCode) -> String {
    let name = key.name();
    let short = name
        .strip_prefix("Key")
        .or_else(|| name.strip_prefix("Digit"));
    if let Some(short) = short.filter(|short| short.len() == 1) {
        return short.to_owned();
    }
    let mut text = String::new();
    for letter in name.chars() {
        if !text.is_empty() && letter.is_ascii_uppercase() {
            text.push(' ');
        }
        text.push(letter);
    }
    text
}
pub fn show_keys(keys: &[KeyCode]) -> String {
    let shown: Vec<_> = keys.iter().map(|key| show_key(*key)).collect();
    shown.join(", ")
}

/// Any spelling of a key: with or without spaces and capitals, short or by its full name.
fn find_key(typed: &str) -> Option<KeyCode> {
    let squeeze = |text: &str| text.replace(' ', "").to_ascii_lowercase();
    let wanted = squeeze(typed);
    KeyCode::all().find(|key| wanted == squeeze(&show_key(*key)) || wanted == squeeze(key.name()))
}
/// The keys of a typed list, and the words in it that name none.
pub fn read_keys(typed: &str) -> (Vec<KeyCode>, Vec<String>) {
    let mut keys = Vec::new();
    let mut unknown = Vec::new();
    for word in typed
        .split(',')
        .map(str::trim)
        .filter(|word| !word.is_empty())
    {
        match find_key(word) {
            Some(key) => keys.push(key),
            None => unknown.push(word.to_owned()),
        }
    }
    (keys, unknown)
}

fn keys_of(names: &Json) -> Vec<KeyCode> {
    names.texts().filter_map(KeyCode::from_name).collect()
}
fn write_keys(keys: Vec<KeyCode>) -> Json {
    InputKeyList(keys).to_json(FieldFilter::Saved)
}
fn is_of(key: KeyCode, device: InputDeviceKind) -> bool {
    key.is_gamepad() == (device == InputDeviceKind::Gamepad)
}

impl KeyRow {
    /// The tuning that every list of keys is in.
    pub const OWNER: &'static str = InputBindingsParams::RESOURCE_NAME;

    /// The list with these keys in place of the device's own. The keyboard's and the mouse's come first.
    pub fn replace_keys_of(&self, device: InputDeviceKind, keys: &[KeyCode]) -> Json {
        let held = keys_of(&self.current);
        let (own, others): (Vec<_>, Vec<_>) = held.into_iter().partition(|key| is_of(*key, device));
        if own == keys {
            // The devices' keys may be mixed, and an edit that changes nothing leaves them so.
            return self.current.clone();
        }
        let parts = if device == InputDeviceKind::Gamepad {
            [&others[..], keys]
        } else {
            [keys, &others[..]]
        };
        let mut all = Vec::new();
        for key in parts.concat() {
            if !all.contains(&key) {
                all.push(key);
            }
        }
        write_keys(all)
    }
    pub(crate) fn holds(&self, key: KeyCode) -> bool {
        keys_of(&self.current).contains(&key)
    }
    pub(crate) fn with_key(&self, key: KeyCode) -> Json {
        let mut keys = keys_of(&self.current);
        keys.push(key);
        write_keys(keys)
    }
}

/// What else the key does in the context of the list at `path`: "jump, Move/Forward".
pub fn list_key_uses(bindings: &Json, path: &[String], key: KeyCode) -> String {
    fn find(value: &Json, name: &Json, at: Vec<String>, found: &mut Vec<Vec<String>>) {
        if value.elements().contains(name) {
            found.push(at);
        } else {
            for (inner, value) in value.members() {
                find(
                    value,
                    name,
                    [at.clone(), vec![inner.clone()]].concat(),
                    found,
                );
            }
        }
    }
    let Some(context) = path.get(..CONTEXT_DEPTH) else {
        return String::new();
    };
    let mut found = Vec::new();
    let name = Json::from(key.name());
    find(read_at(bindings, context), &name, Vec::new(), &mut found);
    let others = found.iter().filter(|at| **at != path[CONTEXT_DEPTH..]);
    let names = others.map(|at| match &at[..] {
        // An action's name says enough.
        [list, name] if list == "actions" => name.clone(),
        [.., of, name] => format!("{of}/{name}"),
        _ => at.join("/"),
    });
    names.collect::<Vec<_>>().join(", ")
}

impl EditorContext<'_> {
    /// Keys typed into one of the row's two fields: the keyboard's with the mouse's, and the gamepad's.
    pub(crate) fn type_keys(&mut self, row: &KeyRow, asked: &UiRequestedAction) {
        let device = match asked.action.text() {
            "editor.field_x" => InputDeviceKind::KeyboardMouse,
            "editor.field_y" => InputDeviceKind::Gamepad,
            _ => return,
        };
        if !asked.value.ends_text_edit() {
            return;
        }
        let (keys, unknown) = read_keys(&asked.text);
        let is_nothing_known = keys.is_empty() && !unknown.is_empty();
        if !unknown.is_empty() {
            ValueNotice::UnknownKeys(unknown.join(", ")).show(self);
        }
        let changed = row.replace_keys_of(device, &keys);
        if !is_nothing_known && changed != row.current {
            self.edit_tuning(KeyRow::OWNER, &row.path, changed);
        }
    }
}

/// Puts together the rows of the input bindings.
pub(crate) struct BindingRows<'a, 'rows> {
    pub cx: &'a EditorContext<'a>,
    pub rows: &'a mut FieldRows<'rows>,
    /// The bindings as they are.
    pub live: &'a Json,
    /// The list that takes the next pressed key.
    pub waiting: Option<&'a [String]>,
}

fn under(path: &[String], key: &str) -> Vec<String> {
    let mut longer = path.to_vec();
    longer.push(key.to_owned());
    longer
}
fn group_name(name: &str) -> String {
    format!("{}/{name}", KeyRow::OWNER)
}

impl BindingRows<'_, '_> {
    pub(crate) fn add_all(&mut self) {
        self.add_plain_fields(InputBindingsParams::info(), &[]);
        let mut names: Vec<_> = self.live["contexts"].members().keys().collect();
        // The game's own contexts come first, then the engine's free camera and UI keys.
        names.sort_by_key(|name| is_of_engine(name));
        for name in names {
            self.add_context(name);
        }
        let sticks = self.cx.text("editor.input.sticks");
        if self
            .rows
            .add_opener(Level::Group, group_name("gamepad"), sticks)
        {
            self.add_plain_fields(GamepadCurveParams::info(), &["gamepad".to_owned()]);
        }
    }

    fn add_context(&mut self, name: &str) {
        let label = [("name", name.into())];
        let label = self.cx.text_with("editor.input.context", label);
        let starts_open = !is_of_engine(name);
        if !self.rows.add_group(group_name(name), label, starts_open) {
            return;
        }
        let path = ["contexts".to_owned(), name.to_owned()];
        self.add_plain_fields(InputContextBindings::info(), &path);
        self.add_keys_heading();
        let context = read_at(self.live, &path);
        let actions = under(&path, "actions");
        for action in context["actions"].members().keys() {
            self.add_keys(action.clone(), under(&actions, action), "");
        }
        self.add_axes(name, context, "axes_2d", Self::add_axis_2d);
        self.add_axes(name, context, "axes", Self::add_axis);
    }

    fn add_axes(&mut self, of: &str, context: &Json, kind: &str, add: fn(&mut Self, &[String])) {
        let axes = ["contexts", of, kind].map(str::to_owned);
        for axis in context[kind].members().keys() {
            let label = [("context", of.into()), ("name", axis.as_str().into())];
            let label = self.cx.text_with("editor.input.axis", label);
            let group = group_name(&format!("{of}/{kind}/{axis}"));
            if self.rows.add_opener(Level::Group, group, label) {
                add(self, &under(&axes, axis));
            }
        }
    }

    fn add_axis_2d(&mut self, path: &[String]) {
        self.add_keys_heading();
        for (key, label) in [
            ("up", "editor.input.up"),
            ("down", "editor.input.down"),
            ("left", "editor.input.left"),
            ("right", "editor.input.right"),
        ] {
            self.add_keys(self.cx.text(label), under(path, key), "");
        }
        self.add_sources(InputAxis2dBinding::info(), path);
    }

    fn add_sources(&mut self, info: &'static TypeInfo, path: &[String]) {
        if let Some(sources) = info.find_field("sources") {
            let owner = FieldOwner::Tuning(KeyRow::OWNER);
            let sources = FieldValue::read(owner, path, sources, read_at(self.live, path));
            self.rows.add_value(sources);
        }
    }

    fn add_axis(&mut self, path: &[String]) {
        self.add_keys_heading();
        for (key, label) in [
            ("positive_keys", "editor.input.positive_keys"),
            ("negative_keys", "editor.input.negative_keys"),
        ] {
            self.add_keys(self.cx.text(label), under(path, key), "");
        }
        let info = InputAxisBinding::info();
        self.add_sources(info, path);
        self.add_plain_fields(info, path);
    }

    /// The fields that are no maps, lists or structures; those get rows of their own.
    fn add_plain_fields(&mut self, info: &'static TypeInfo, path: &[String]) {
        let values = read_at(self.live, path);
        let is_plain = |kind| !matches!(kind, FieldKind::Object | FieldKind::Array);
        let fields = info.fields.iter();
        for field in fields.filter(|field| is_shown(field) && is_plain(field.kind)) {
            let owner = FieldOwner::Tuning(KeyRow::OWNER);
            self.rows
                .add_value(FieldValue::read(owner, path, field, values));
        }
    }

    fn add_keys_heading(&mut self) {
        let item = EditorFieldItem {
            template: row_file("keys_heading"),
            ..EditorFieldItem::default()
        };
        self.rows.add_row(RowSource::Heading, item);
    }

    fn add_keys(&mut self, label: String, path: Vec<String>, note: &str) {
        let current = read_at(self.live, &path).clone();
        let keys = keys_of(&current);
        let of_device = |device| {
            let own = keys.iter().copied().filter(|key| is_of(*key, device));
            show_keys(&own.collect::<Vec<_>>())
        };
        let shown = if keys.is_empty() {
            self.cx.text("editor.shortcut.no_key")
        } else {
            show_keys(&keys)
        };
        let is_waiting = self.waiting == Some(&path[..]);
        let item = EditorFieldItem {
            template: row_file("keys"),
            label_style: StringId::new(if is_waiting {
                "editor_question"
            } else {
                "editor_body"
            }),
            tip: format!("{label}: {shown}{note}"),
            label,
            x: of_device(InputDeviceKind::KeyboardMouse),
            y: of_device(InputDeviceKind::Gamepad),
            ..EditorFieldItem::default()
        };
        self.rows
            .add_row(RowSource::Keys(KeyRow { path, current }), item);
    }
}

fn is_of_engine(context: &str) -> bool {
    [
        FREE_FLY_CAMERA_INPUT_CONTEXT.text(),
        UI_INPUT_CONTEXT.text(),
    ]
    .contains(&context)
}

/// The picture of every key in input prompts, by device.
pub(crate) fn add_prompt_rows(
    cx: &EditorContext,
    rows: &mut FieldRows,
    name: &'static str,
    live: &Json,
) {
    let Some(image) = InputPromptImage::info().find_field("image") else {
        return;
    };
    let keyboard = cx.text("editor.input.keyboard_mouse");
    for (device, label) in [
        ("KeyboardMouse", &*keyboard),
        ("Xbox", "Xbox"),
        ("PlayStation", "PlayStation"),
        ("Switch", "Switch"),
    ] {
        if !rows.add_opener(Level::Group, format!("{name}/{device}"), label.to_owned()) {
            continue;
        }
        for (place, prompt) in live[device].elements().iter().enumerate() {
            let path = [device.to_owned(), place.to_string()];
            let first = rows.len();
            rows.add_value(FieldValue::read(
                FieldOwner::Tuning(name),
                &path,
                image,
                prompt,
            ));
            let key = prompt["key"].as_str().and_then(KeyCode::from_name);
            for row in rows.since(first) {
                row.item.template = row_file("image");
                row.item.label = key.map(show_key).unwrap_or_default();
            }
        }
    }
}
