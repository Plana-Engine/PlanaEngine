use crate::error::Result;
use crate::json::Json;
use crate::names::describe_unknown_name;
use crate::reflect::{FieldFilter, FieldKind, FieldValue};
use crate::string_id::StringId;
use crate::{NamedEnum, Reflect, bail, json_object};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiTextEdit {
    #[default]
    Typed,
    Submitted,
    /// The player went to another control without Enter.
    Left,
    /// Up on the first line of a field. The player goes on typing.
    Above,
    /// Down on its last line. The player goes on typing.
    Below,
    /// Paste, while the clipboard holds no text but perhaps a picture or files. The player goes on typing.
    PastedNoText,
}

/// A value that an action takes from the control that asks for it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UiActionPart {
    /// Of a Checkbox.
    Checked,
    /// Of a Slider.
    Slider,
    /// Of a Dropdown.
    Option,
    /// Of a TextInput, or what a DragSource carries to a DropTarget.
    Text,
    /// Of a TextInput: whether the player types, pressed Enter or left the field.
    TextEdit,
    /// The row of a UiList that the control is in.
    Row,
}

/// An action that a screen may ask for.
#[derive(Clone, Copy, Debug)]
pub struct UiActionInfo {
    pub name: StringId,
    /// `None` when only the code that hears the action knows.
    pub takes: Option<&'static [UiActionPart]>,
    /// The enum and variant that it is in the game's code, or "".
    pub code: &'static str,
}
impl From<StringId> for UiActionInfo {
    fn from(name: StringId) -> Self {
        Self {
            name,
            takes: None,
            code: "",
        }
    }
}

/// What the player set a UI control to. In JSON `"Pressed"`, or the kind with its value: `{"checked": true}`.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub enum UiControlValue {
    /// A button, a tab or a drop target: it has no value.
    #[default]
    Pressed,
    /// Of a checkbox.
    Checked(bool),
    Slider(f32),
    /// Index of the option chosen in a dropdown.
    Option(u32),
    /// Of a text field: a keystroke, Enter, or another control taking the focus.
    TextEdit(UiTextEdit),
}

impl UiControlValue {
    /// Whether a text field asked and the player is done with it.
    pub fn ends_text_edit(self) -> bool {
        matches!(
            self,
            Self::TextEdit(UiTextEdit::Submitted | UiTextEdit::Left)
        )
    }
}

impl FieldValue for UiControlValue {
    const KIND: FieldKind = FieldKind::Object;
    fn to_json(&self, filter: FieldFilter) -> Json {
        match self {
            Self::Pressed => "Pressed".into(),
            Self::Checked(checked) => json_object! { "checked": *checked },
            Self::Slider(value) => json_object! { "slider": *value },
            Self::Option(option) => json_object! { "option": *option },
            Self::TextEdit(edit) => json_object! { "text_edit": edit.to_json(filter) },
        }
    }
    fn from_json(value: &Json, filter: FieldFilter) -> Result<Self> {
        if value.as_str() == Some("Pressed") {
            return Ok(Self::Pressed);
        }
        let mut members = value.members().iter();
        let (Some((kind, value)), None) = (members.next(), members.next()) else {
            bail!(
                "expected \"Pressed\" or one kind of control with its value ({{\"checked\": true}})"
            );
        };
        let read = match kind.as_str() {
            "checked" => bool::from_json(value, filter).map(Self::Checked),
            "slider" => f32::from_json(value, filter).map(Self::Slider),
            "option" => u32::from_json(value, filter).map(Self::Option),
            "text_edit" => UiTextEdit::from_json(value, filter).map(Self::TextEdit),
            _ => {
                let known = ["Pressed", "checked", "slider", "option", "text_edit"];
                bail!("{}", describe_unknown_name("control value", kind, &known));
            }
        };
        read.map_err(|error| error.context(kind))
    }
    fn schema() -> Json {
        let kind = |name: &str, value: Json| {
            json_object! {
                "type": "object", "additionalProperties": false, "required": vec![name],
                "properties": Json::Object([(name.to_owned(), value)].into()),
            }
        };
        json_object! { "anyOf": vec![
            json_object! { "type": "string", "enum": vec!["Pressed"] },
            kind("checked", bool::schema()),
            kind("slider", f32::schema()),
            kind("option", u32::schema()),
            kind("text_edit", UiTextEdit::schema()),
        ] }
    }
}

/// The row of a `UiList` that a control is in
#[derive(Clone, Copy, Debug, PartialEq, Eq, Reflect)]
pub struct UiRowPlace {
    /// The name of the UiList's entity
    pub list: Option<StringId>,
    /// Index of the row's item in the list
    pub item: u32,
}
