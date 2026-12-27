//! The rows that show and edit the values of components, tunings and files.

mod edits;
mod numbers;
mod open_value;
mod rows;
mod value;

use plana_core::string_id::StringId;
use plana_world::Reflect;

pub use edits::{FieldEditing, TypedAngles};
pub(crate) use numbers::{keep_three_digits, round_to};
pub use numbers::{parse_number, show_number, split_unit};
pub(crate) use open_value::round_life;
pub use open_value::{OpenValue, ValueEdit};

pub(crate) use rows::is_shown;
pub use rows::{FieldButton, FieldRow, FieldRows, Level, RowSource, Section, Sections, ShownRows};
pub use value::{FieldOwner, FieldValue, ValueNotice, ValueShape};
pub(crate) use value::{RESTING_FRACTION, read_at};

/// A file for `EditorFieldItem::template`.
pub(crate) fn row_file(name: &str) -> String {
    format!("engine://editor/ui/field_rows/{name}.ui.json")
}

/// One row of a list of fields. Its template is one of `engine://editor/ui/field_rows/`; without one it is a text field.
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct EditorFieldItem {
    /// The list keeps the row while other rows come and go around it
    pub key: String,
    pub template: String,
    pub label: String,
    #[field(default = StringId::new("editor_body"))]
    pub label_style: StringId,
    pub tip: String,
    /// In small letters at the right end of a header, such as the entity its values are saved on
    pub note: String,
    pub value: String,
    #[field(default = StringId::new("editor_body"))]
    pub value_style: StringId,
    /// The number's unit ("m"), at the right end of its field
    pub unit: String,
    pub x: String,
    pub y: String,
    pub z: String,
    pub w: String,
    pub checked: bool,
    /// The row has a tick that sets the field or leaves it unset
    pub is_optional: bool,
    pub is_set: bool,
    /// The row has a button that puts back the value it started from
    pub can_reset: bool,
    pub fraction: f32,
    /// No limits: the slider scales the number by how far it is dragged from its middle
    pub endless: bool,
    /// The drawing that shows a color or keys; a click on it opens the value editor
    pub drawing: String,
    pub options: Vec<String>,
    pub selected: u32,
}
