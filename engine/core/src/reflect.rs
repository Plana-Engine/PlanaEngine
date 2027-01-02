//! What a type's fields are called, what they mean and how they go to and from JSON.
//! `#[derive(Reflect)]` writes all of it from the struct itself.

use std::collections::BTreeMap;
use std::ops::BitOr;

pub use plana_derive::{NamedEnum, Reflect};

use crate::angle::{Degrees, Radians};
use crate::bits::{BitReader, BitWriter};
use crate::error::{Error, Result};
use crate::json::Json;
use crate::math::{self, Quat, Vec2, Vec3, Vec4, WorldPosition};
use crate::names::describe_unknown_name;
use crate::string_id::StringId;
use crate::uuid::Uuid;
use crate::{bail, json_object};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FieldKind {
    Bool,
    I32,
    U32,
    I64,
    U64,
    F32,
    F64,
    String,
    Vec2,
    Vec3,
    Vec4,
    Quat,
    WorldPosition,
    EntityRef,
    Enum,
    Array,
    Object,
    StringId,
}
impl FieldKind {
    pub fn is_whole_number(self) -> bool {
        matches!(self, Self::I32 | Self::U32 | Self::I64 | Self::U64)
    }
    /// One number; a vector is several.
    pub fn is_number(self) -> bool {
        self.is_whole_number() || matches!(self, Self::F32 | Self::F64)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FieldFilter {
    All,
    /// All fields, so that whoever reads them has the same values to the last bit. A rotation is a quaternion.
    Exact,
    Saved,
    /// What a content file holds: `Saved` without the view options.
    InFile,
    Editable,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct FieldFlags {
    pub transient: bool,
    /// Also transient.
    pub read_only: bool,
    pub required: bool,
    /// A linear RGB or RGBA color, 1 being white; a channel may go above 1.
    pub linear_color: bool,
    /// A person seldom changes it: the Editor lists it under a closed Advanced row.
    pub advanced: bool,
    /// How the person looks at the world, not a part of it: changing it leaves nothing to save.
    pub view_option: bool,
}

/// A value that can be a reflected field.
#[diagnostic::on_unimplemented(
    message = "`{Self}` cannot be a reflected field",
    note = "a list is a `Vec<T>`, also where its length never changes; a struct derives `Reflect`, an enum `NamedEnum`",
    note = "an entity is kept as an `EntityRef`, which a save and a rewind find again"
)]
pub trait FieldValue: Sized {
    const KIND: FieldKind;
    const ELEMENT_KIND: FieldKind = FieldKind::I32;
    /// How an `Option` of it writes `None`: as this text, which is no value of this type, or as null.
    const NONE_TEXT: Option<&str> = None;
    fn to_json(&self, filter: FieldFilter) -> Json;
    /// `filter` says which fields of a value inside this one may be named.
    fn from_json(value: &Json, filter: FieldFilter) -> Result<Self>;
    /// Takes what `value` names and keeps the rest; only a map or a reflected struct has a rest.
    fn merge(&mut self, value: &Json, filter: FieldFilter) -> Result<()> {
        *self = Self::from_json(value, filter)?;
        Ok(())
    }
    fn schema() -> Json {
        kind_schema(Self::KIND, Self::ELEMENT_KIND)
    }
    fn reflected() -> Option<&'static TypeInfo> {
        None
    }
    /// Brings the fields of the structs inside a value of this type to their limits. Returns whether that changed it.
    fn fit_inside(_value: &mut Json) -> bool {
        false
    }
    /// Of an array; `element_to_json` reads one of its elements.
    fn element_count(&self) -> usize {
        0
    }
    fn element_to_json(&self, _index: usize, _filter: FieldFilter) -> Json {
        Json::Null
    }
    fn element_type() -> Option<&'static TypeInfo> {
        None
    }
    fn enum_names() -> Vec<&'static str> {
        Vec::new()
    }
    /// For an optional field: what it starts from when a person sets it in the Editor.
    fn value_when_set() -> Option<Json> {
        None
    }
}

/// Whose value of a field counts in a multiplayer game.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum FieldDecider {
    #[default]
    Host,
    /// The machine that steers the entity.
    Owner,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Replication {
    pub decided_by: FieldDecider,
    /// Numbers are rounded to a multiple of it, which saves bandwidth; 0 sends them exactly.
    pub precision: f64,
}

#[derive(Clone)]
pub struct FieldInfo {
    pub key: &'static str,
    pub description: &'static str,
    pub kind: FieldKind,
    pub element_kind: FieldKind,
    pub element_type: fn() -> Option<&'static TypeInfo>,
    fit_inside: fn(&mut Json) -> bool,
    pub flags: FieldFlags,
    pub enum_names: Vec<&'static str>,
    pub minimum: Option<f64>,
    pub maximum: Option<f64>,
    /// The values people usually pick; `minimum` and `maximum` still decide what is valid.
    pub slider: Option<(f64, f64)>,
    pub step: f64,
    pub value_when_set: Option<Json>,
    /// Every machine of a multiplayer game sees the field.
    pub replication: Option<Replication>,
    /// Writing the field keeps what the new value does not name: entries of a map, and fields of a struct in it.
    pub keeps_unnamed_entries: bool,
    schema: fn() -> Json,
}

impl FieldInfo {
    pub fn of<T: FieldValue>(key: &'static str) -> Self {
        Self {
            key,
            description: "",
            kind: T::KIND,
            element_kind: T::ELEMENT_KIND,
            element_type: T::element_type,
            fit_inside: T::fit_inside,
            flags: FieldFlags::default(),
            enum_names: T::enum_names(),
            minimum: None,
            maximum: None,
            slider: None,
            step: 0.0,
            value_when_set: T::value_when_set(),
            replication: None,
            keeps_unnamed_entries: false,
            schema: T::schema,
        }
    }

    /// For an optional field that replaces the field of `T` with the same key while it is set: it has the same meaning and
    /// limits, and starts from the default there.
    pub fn describe_as<T: Reflect>(&mut self) {
        let place = T::info()
            .fields
            .iter()
            .position(|field| field.key == self.key);
        let place = place.unwrap_or_else(|| panic!("{} has no field {}", T::NAME, self.key));
        *self = Self {
            kind: self.kind,
            element_kind: self.element_kind,
            element_type: self.element_type,
            fit_inside: self.fit_inside,
            value_when_set: Some(T::default().read_field(place, FieldFilter::Saved)),
            schema: self.schema,
            ..T::info().fields[place].clone()
        };
    }

    pub fn passes(&self, filter: FieldFilter) -> bool {
        match filter {
            FieldFilter::All | FieldFilter::Exact => true,
            FieldFilter::Saved => !self.flags.transient,
            FieldFilter::InFile => !self.flags.transient && !self.flags.view_option,
            FieldFilter::Editable => !self.flags.read_only,
        }
    }

    fn supports_range(&self) -> bool {
        has_limits(if self.kind == FieldKind::Array {
            self.element_kind
        } else {
            self.kind
        })
    }

    /// Whether the field may hold the value, as far as its limits say.
    pub fn check(&self, value: &Json) -> Result<()> {
        check_limits(self.minimum, self.maximum, value)
    }

    /// A whole number without limits, a text or a name is always one that a file can hold.
    fn may_not_fit(&self) -> bool {
        match self.kind {
            FieldKind::Array | FieldKind::Object => true,
            FieldKind::Bool
            | FieldKind::String
            | FieldKind::StringId
            | FieldKind::EntityRef
            | FieldKind::Enum => false,
            _ => !self.kind.is_whole_number() || self.minimum.is_some() || self.maximum.is_some(),
        }
    }

    /// Brings every number of the value to the nearest one that `check` allows. Returns whether that changed it.
    fn fit(&self, value: &mut Json) -> bool {
        fit_numbers(self.minimum, self.maximum, value) | (self.fit_inside)(value)
    }

    pub fn json_schema(&self) -> Json {
        let mut schema = (self.schema)();
        if !self.description.is_empty() {
            schema.set("description", self.description);
        }
        if self.minimum.is_some() || self.maximum.is_some() {
            let numbers = numbers_in(&mut schema);
            if let Some(minimum) = self.minimum {
                numbers.set("minimum", minimum);
            }
            if let Some(maximum) = self.maximum {
                numbers.set("maximum", maximum);
            }
        }
        if self.step > 0.0 {
            schema.set("x_step", self.step);
        }
        if self.flags.linear_color {
            schema.set("x_linear_color", true);
        }
        schema.set("readOnly", self.flags.read_only);
        schema.set("x_transient", self.flags.transient);
        schema
    }
}

/// The part of a field's schema that describes its numbers, inside optional values and lists.
fn numbers_in(schema: &mut Json) -> &mut Json {
    if schema.contains("anyOf") {
        numbers_in(&mut schema["anyOf"][0])
    } else if schema["type"].as_str() == Some("array") {
        numbers_in(&mut schema["items"])
    } else {
        schema
    }
}

fn has_limits(kind: FieldKind) -> bool {
    kind.is_number() || matches!(kind, FieldKind::Vec2 | FieldKind::Vec3 | FieldKind::Vec4)
}

fn fit_numbers(minimum: Option<f64>, maximum: Option<f64>, value: &mut Json) -> bool {
    if minimum.is_none() && maximum.is_none() {
        return false;
    }
    if let Json::Array(elements) = value {
        let fit = |element| fit_numbers(minimum, maximum, element);
        return elements.iter_mut().map(fit).fold(false, BitOr::bitor);
    }
    let Some(number) = value.as_f64() else {
        return false;
    };
    let limit = match (minimum, maximum) {
        (Some(minimum), _) if number < minimum => minimum,
        (_, Some(maximum)) if number > maximum => maximum,
        _ => return false,
    };
    *value = match value {
        Json::Integer(_) => Json::Integer(limit as i64),
        Json::Unsigned(_) => Json::Unsigned(limit as u64),
        _ => Json::Number(limit),
    };
    true
}

pub fn check_limits(minimum: Option<f64>, maximum: Option<f64>, value: &Json) -> Result<()> {
    if value.is_array() {
        return value
            .elements()
            .iter()
            .try_for_each(|item| check_limits(minimum, maximum, item));
    }
    let Some(number) = value.as_f64() else {
        return Ok(());
    };
    if minimum.is_none_or(|minimum| number >= minimum)
        && maximum.is_none_or(|maximum| number <= maximum)
    {
        return Ok(());
    }
    let allowed = match (minimum, maximum) {
        (Some(minimum), Some(maximum)) => format!("allowed range is {minimum} to {maximum}"),
        (Some(minimum), None) => format!("allowed values are {minimum} or more"),
        (None, Some(maximum)) => format!("allowed values are {maximum} or less"),
        (None, None) => return Ok(()),
    };
    bail!(
        "value {} is out of range: {allowed}",
        value.to_compact_text()
    )
}

pub struct TypeInfo {
    pub name: &'static str,
    pub description: &'static str,
    pub fields: Vec<FieldInfo>,
    pub runtime_only: bool,
    pub root_only: bool,
    /// Runtime state that a save game keeps; a scene file never holds it.
    pub saved_in_game: bool,
    /// Says how the entity came to be, so no edit adds, changes or removes it.
    pub fixed_at_spawn: bool,
    pub required_components: &'static [&'static str],
    pub conflicting_components: &'static [&'static str],
}

/// The fields of `T` as fields of the struct that holds it as `key`.
pub fn flattened_fields<T: Reflect>(key: &str) -> impl Iterator<Item = FieldInfo> {
    T::info().fields.iter().map(move |field| FieldInfo {
        key: format!("{key}.{}", field.key).leak(),
        ..field.clone()
    })
}

impl TypeInfo {
    pub fn new(name: &'static str, description: &'static str, fields: Vec<FieldInfo>) -> Self {
        Self {
            name,
            description,
            fields,
            runtime_only: false,
            root_only: false,
            saved_in_game: false,
            fixed_at_spawn: false,
            required_components: &[],
            conflicting_components: &[],
        }
    }

    /// Checks the settings against each other; `#[derive(Reflect)]` calls it once.
    #[must_use]
    pub fn finish(mut self) -> Self {
        for field in &mut self.fields {
            let place = format!("{}.{}", self.name, field.key);
            if self.runtime_only {
                assert_eq!(
                    field.flags,
                    FieldFlags::default(),
                    "{place}: fields of a runtime-only type take no flags (they are all transient and read-only)"
                );
                field.flags.transient = true;
                field.flags.read_only = true;
            }
            let limited =
                field.minimum.is_some() || field.maximum.is_some() || field.slider.is_some();
            assert!(
                !limited || field.supports_range(),
                "{place}: a range needs a number or vector field"
            );
            assert!(
                !field.flags.linear_color
                    || matches!(
                        field.kind,
                        FieldKind::Vec3 | FieldKind::Vec4 | FieldKind::Object
                    ),
                "{place}: linear_color needs a Vec3 or Vec4 field, or one that holds such colors"
            );
        }
        self
    }

    pub fn find_field(&self, key: &str) -> Option<&FieldInfo> {
        self.fields.iter().find(|field| field.key == key)
    }

    pub fn has_replicated_field(&self) -> bool {
        self.fields.iter().any(|field| field.replication.is_some())
    }

    /// Brings the values of a struct of this type to its limits, which reading them checks. Returns the changed fields.
    pub fn fit_to_limits(&self, values: &mut Json) -> Vec<&'static str> {
        let mut changed = Vec::new();
        for field in self.fields.iter().filter(|field| field.may_not_fit()) {
            if values.contains(field.key) && field.fit(&mut values[field.key]) {
                changed.push(field.key);
            }
        }
        changed
    }

    pub fn check_required_fields(&self, object: &Json) -> Result<()> {
        for field in self.fields.iter().filter(|field| field.flags.required) {
            if object[field.key].is_null() {
                let about = if field.description.is_empty() {
                    String::new()
                } else {
                    format!(" ({})", field.description)
                };
                bail!(
                    "{}: missing required field '{}'{about}",
                    self.name,
                    field.key
                );
            }
        }
        Ok(())
    }

    pub fn json_schema(&self) -> Json {
        let mut properties = Json::object();
        for field in &self.fields {
            properties.set(field.key, field.json_schema());
        }
        let required: Vec<_> = self
            .fields
            .iter()
            .filter(|field| field.flags.required)
            .map(|field| field.key)
            .collect();
        let mut schema = json_object! {
            "type": "object", "title": self.name, "additionalProperties": false, "properties": properties,
        };
        if !required.is_empty() {
            schema.set("required", required);
        }
        if !self.description.is_empty() {
            schema.set("description", self.description);
        }
        schema
    }
}

/// A struct whose fields the engine can list, read and write by name.
pub trait Reflect: Clone + Default + 'static {
    const NAME: &'static str;
    fn info() -> &'static TypeInfo;
    /// The field at `index` of `info().fields`.
    fn read_field(&self, index: usize, filter: FieldFilter) -> Json;
    /// Of the field at `index`, when it is an array.
    fn count_elements(&self, index: usize) -> usize;
    fn read_element(&self, index: usize, element: usize, filter: FieldFilter) -> Json;
    /// Stores the value without checking the field's limits; `patch` checks them, `fit_to_limits` keeps to them.
    fn write_field(&mut self, index: usize, value: &Json, filter: FieldFilter) -> Result<()>;
    /// Only a field with `FieldInfo::replication` travels between machines.
    fn pack_field(&self, index: usize, writer: &mut BitWriter);
    fn unpack_field(&mut self, index: usize, reader: &mut BitReader) -> Option<()>;

    fn to_json(&self, filter: FieldFilter) -> Json {
        let mut object = Json::object();
        for (index, field) in Self::info().fields.iter().enumerate() {
            if field.passes(filter) {
                object.set(field.key, self.read_field(index, filter));
            }
        }
        object
    }

    /// Brings the values to their limits, which reading them from JSON checks. Returns the changed fields; refuses a
    /// value with a number that is not finite.
    fn fit_to_limits(&mut self) -> Result<Vec<&'static str>> {
        let mut changed = Vec::new();
        for (index, field) in Self::info().fields.iter().enumerate() {
            if !field.may_not_fit() {
                continue;
            }
            let mut value = self.read_field(index, FieldFilter::All);
            if let Some(place) = value.find_not_finite() {
                bail!("{}{place} is not a finite number", field.key);
            }
            if field.fit(&mut value) {
                self.write_field(index, &value, FieldFilter::All)?;
                changed.push(field.key);
            }
        }
        Ok(changed)
    }

    /// Writes the fields that `patch` names: all of them, or none when one is refused.
    fn patch(&mut self, patch: &Json, filter: FieldFilter) -> Result<()> {
        let info = Self::info();
        let name = info.name;
        if !patch.is_object() {
            bail!("{name}: expected JSON object");
        }
        for key in patch.members().keys() {
            let Some(field) = info.find_field(key) else {
                let known: Vec<_> = info
                    .fields
                    .iter()
                    .filter(|field| field.passes(filter))
                    .map(|field| field.key)
                    .collect();
                bail!("{name}: {}", describe_unknown_name("field", key, &known));
            };
            if !field.passes(filter) {
                let reason = if filter == FieldFilter::Editable {
                    "read-only runtime field"
                } else {
                    "transient field is not saved in files"
                };
                return Err(Error::refused(format!("{name}.{key}: {reason}")));
            }
        }
        let mut edited = self.clone();
        // In the order of the keys, so that the first bad one is the one reported.
        for (key, value) in patch.members() {
            for (index, field) in info
                .fields
                .iter()
                .enumerate()
                .filter(|(_, field)| field.key == key)
            {
                field
                    .check(value)
                    .and_then(|()| edited.write_field(index, value, filter))
                    .map_err(|error| error.context(format!("{name}.{key}")))?;
            }
        }
        *self = edited;
        Ok(())
    }
}

/// A value of its own from JSON: what is left out keeps its default, and required fields must be there.
pub fn read_whole<T: Reflect>(value: &Json, filter: FieldFilter) -> Result<T> {
    let mut read = T::default();
    read.patch(value, filter)?;
    T::info().check_required_fields(value)?;
    Ok(read)
}

/// An enum that is written as the name of its value.
pub trait NamedEnum: Copy + PartialEq + 'static {
    const ALL: &'static [(&'static str, Self)];

    fn name(self) -> &'static str {
        Self::ALL
            .iter()
            .find(|(_, value)| *value == self)
            .map_or("", |(name, _)| name)
    }
    fn from_name(name: &str) -> Option<Self> {
        Self::ALL
            .iter()
            .find(|(known, _)| *known == name)
            .map(|(_, value)| *value)
    }
}

pub fn read_enum<T: NamedEnum>(value: &Json) -> Result<T> {
    let Some(name) = value.as_str() else {
        bail!("expected an enum name string")
    };
    T::from_name(name).ok_or_else(|| {
        let known: Vec<_> = T::ALL.iter().map(|(name, _)| *name).collect();
        Error::invalid(describe_unknown_name("name", name, &known))
    })
}

pub fn enum_schema<T: NamedEnum>() -> Json {
    json_object! { "type": "string", "enum": T::ALL.iter().map(|(name, _)| *name).collect::<Vec<_>>() }
}

pub fn kind_schema(kind: FieldKind, element_kind: FieldKind) -> Json {
    let numbers = |count: u32| {
        json_object! {
            "type": "array", "items": json_object! { "type": "number" }, "minItems": count, "maxItems": count,
        }
    };
    match kind {
        FieldKind::Bool => json_object! { "type": "boolean" },
        FieldKind::I32 | FieldKind::I64 => json_object! { "type": "integer" },
        FieldKind::U32 | FieldKind::U64 => json_object! { "type": "integer", "minimum": 0 },
        FieldKind::F32 | FieldKind::F64 => json_object! { "type": "number" },
        FieldKind::String | FieldKind::StringId | FieldKind::Enum => {
            json_object! { "type": "string" }
        }
        FieldKind::EntityRef => json_object! { "type": "string", "format": "entity name or uuid" },
        FieldKind::Vec2 => numbers(2),
        FieldKind::Vec3 | FieldKind::WorldPosition | FieldKind::Quat => numbers(3),
        FieldKind::Vec4 => numbers(4),
        FieldKind::Array => {
            json_object! { "type": "array", "items": kind_schema(element_kind, FieldKind::I32) }
        }
        FieldKind::Object => json_object! {
            "type": "object",
            "additionalProperties": json_object! { "type": vec!["string", "number", "boolean"] },
        },
    }
}

macro_rules! number_field {
    ($($type:ty, $kind:ident, $is:ident, $read:ident, $wrong_kind:literal, $wrong_value:literal;)*) => { $(
        impl FieldValue for $type {
            const KIND: FieldKind = FieldKind::$kind;
            fn to_json(&self, _: FieldFilter) -> Json {
                Json::from(*self)
            }
            fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
                if !$is(value) {
                    bail!($wrong_kind);
                }
                value.$read().ok_or_else(|| Error::invalid($wrong_value))
            }
        }
    )* };
}
fn is_integer(value: &Json) -> bool {
    matches!(value, Json::Integer(_) | Json::Unsigned(_))
}
fn is_any_number(value: &Json) -> bool {
    value.is_number()
}
fn is_bool(value: &Json) -> bool {
    matches!(value, Json::Bool(_))
}
number_field! {
    bool, Bool, is_bool, as_bool, "expected boolean", "expected boolean";
    i32, I32, is_integer, as_i32, "expected 32-bit signed integer", "integer out of 32-bit signed range";
    u32, U32, is_integer, as_u32, "expected non-negative 32-bit integer", "integer out of 32-bit unsigned range";
    i64, I64, is_integer, as_i64, "expected 64-bit signed integer", "integer out of 64-bit signed range";
    u64, U64, is_integer, as_u64, "expected non-negative 64-bit integer", "expected non-negative 64-bit integer";
    f32, F32, is_any_number, as_f32, "expected float32 number", "expected finite float32 number";
    f64, F64, is_any_number, as_f64, "expected float64 number", "expected finite float64 number";
}

macro_rules! angle_field {
    ($($type:ident),*) => { $(
        impl FieldValue for $type {
            const KIND: FieldKind = FieldKind::F32;
            fn to_json(&self, _: FieldFilter) -> Json {
                Json::from(self.0)
            }
            fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
                if !value.is_number() {
                    bail!("expected angle number");
                }
                value.as_f32().map(Self).ok_or_else(|| Error::invalid("expected finite angle number"))
            }
        }
    )* };
}
angle_field!(Degrees, Radians);

impl FieldValue for String {
    const KIND: FieldKind = FieldKind::String;
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::from(self)
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        value
            .as_str()
            .map(str::to_owned)
            .ok_or_else(|| Error::invalid("expected string"))
    }
}

impl FieldValue for StringId {
    const KIND: FieldKind = FieldKind::StringId;
    const NONE_TEXT: Option<&str> = Some("");
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::from(self.text())
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        value
            .as_str()
            .map(StringId::new)
            .ok_or_else(|| Error::invalid("expected string"))
    }
}

/// Reads a fixed number of numbers: `shape` names them in the message, such as "[x, y, z]".
fn read_numbers<T: Copy + Default, const COUNT: usize>(
    value: &Json,
    read: fn(&Json) -> Option<T>,
    wrong_shape: &str,
    not_finite: &str,
) -> Result<[T; COUNT]> {
    let elements = value.elements();
    if elements.len() != COUNT || !elements.iter().all(Json::is_number) {
        bail!("{wrong_shape}");
    }
    let mut numbers = [T::default(); COUNT];
    for (number, element) in numbers.iter_mut().zip(elements) {
        *number = read(element).ok_or_else(|| Error::invalid(not_finite))?;
    }
    Ok(numbers)
}

macro_rules! vector_field {
    ($($type:ident, $kind:ident, $shape:literal;)*) => { $(
        impl FieldValue for $type {
            const KIND: FieldKind = FieldKind::$kind;
            fn to_json(&self, _: FieldFilter) -> Json {
                Json::from(self.to_array().to_vec())
            }
            fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
                read_numbers(
                    value,
                    Json::as_f32,
                    concat!("expected ", $shape, " numeric array"),
                    concat!("expected finite ", $shape, " numeric array"),
                )
                .map(Self::from)
            }
        }
    )* };
}
vector_field! {
    Vec2, Vec2, "[x, y]";
    Vec3, Vec3, "[x, y, z]";
    Vec4, Vec4, "[x, y, z, w]";
}

impl FieldValue for Quat {
    const KIND: FieldKind = FieldKind::Quat;
    fn to_json(&self, filter: FieldFilter) -> Json {
        if filter == FieldFilter::Exact {
            return Json::from(self.to_array().to_vec());
        }
        let rounded = |angle: f32| {
            let snapped = ((f64::from(angle) * 1e4).round() / 1e4) as f32;
            if snapped == -180.0 {
                180.0
            } else if snapped == 0.0 {
                0.0 // Not -0.
            } else {
                snapped
            }
        };
        Json::from(
            math::pitch_yaw_roll_deg_of(*self)
                .to_array()
                .map(rounded)
                .to_vec(),
        )
    }
    fn from_json(value: &Json, filter: FieldFilter) -> Result<Self> {
        if filter == FieldFilter::Exact {
            let shape = "expected [x, y, z, w]";
            return read_numbers(value, Json::as_f32, shape, shape).map(Self::from_array);
        }
        let degrees: [f32; 3] = read_numbers(
            value,
            Json::as_f32,
            "expected [pitch, yaw, roll] in degrees (x, y, z axes, applied yaw, then pitch, then roll); a 4-number \
             quaternion is not accepted (convert old files with python scripts/content/migrate_scenes.py)",
            "expected finite [pitch, yaw, roll] in degrees",
        )?;
        Ok(math::quat_from_pitch_yaw_roll_deg(degrees.into()))
    }
}

impl FieldValue for WorldPosition {
    const KIND: FieldKind = FieldKind::WorldPosition;
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::from(vec![self.x, self.y, self.z])
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        let [x, y, z] = read_numbers(
            value,
            Json::as_f64,
            "expected [x, y, z] float64 world position array",
            "expected finite float64 world coordinates",
        )?;
        Ok(Self { x, y, z })
    }
}

/// A `Uuid` itself is no field: a link to an entity is an `EntityRef`.
pub fn read_uuid(value: &Json) -> Result<Uuid> {
    let Some(text) = value.as_str() else {
        bail!("expected UUID string")
    };
    Uuid::parse(text).ok_or_else(|| Error::invalid("invalid UUID format (expected 8-4-4-4-12 hex)"))
}

impl FieldValue for Json {
    const KIND: FieldKind = FieldKind::Object;
    fn to_json(&self, _: FieldFilter) -> Json {
        self.clone()
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        Ok(value.clone())
    }
    fn schema() -> Json {
        Json::object()
    }
}

impl<T: FieldValue> FieldValue for Vec<T> {
    const KIND: FieldKind = FieldKind::Array;
    const ELEMENT_KIND: FieldKind = T::KIND;
    fn to_json(&self, filter: FieldFilter) -> Json {
        Json::Array(self.iter().map(|element| element.to_json(filter)).collect())
    }
    fn from_json(value: &Json, filter: FieldFilter) -> Result<Self> {
        if !value.is_array() {
            bail!("expected an array");
        }
        let read = |(index, element)| {
            T::from_json(element, filter).map_err(|error| error.context(format!("element {index}")))
        };
        value.elements().iter().enumerate().map(read).collect()
    }
    fn schema() -> Json {
        json_object! { "type": "array", "items": T::schema() }
    }
    fn element_type() -> Option<&'static TypeInfo> {
        T::reflected()
    }
    fn fit_inside(value: &mut Json) -> bool {
        let Json::Array(elements) = value else {
            return false;
        };
        elements
            .iter_mut()
            .map(T::fit_inside)
            .fold(false, BitOr::bitor)
    }
    fn element_count(&self) -> usize {
        self.len()
    }
    fn element_to_json(&self, index: usize, filter: FieldFilter) -> Json {
        self.get(index)
            .map_or(Json::Null, |element| element.to_json(filter))
    }
}

impl<T: FieldValue> FieldValue for BTreeMap<StringId, T> {
    const KIND: FieldKind = FieldKind::Object;
    const ELEMENT_KIND: FieldKind = T::KIND;
    fn to_json(&self, filter: FieldFilter) -> Json {
        Json::Object(
            self.iter()
                .map(|(name, value)| (name.text().to_owned(), value.to_json(filter)))
                .collect(),
        )
    }
    fn from_json(value: &Json, filter: FieldFilter) -> Result<Self> {
        if !value.is_object() {
            bail!("expected an object keyed by name");
        }
        let read = |(name, entry): (&String, _)| {
            if name.is_empty() {
                bail!("a name cannot be empty");
            }
            let entry =
                T::from_json(entry, filter).map_err(|error| error.context(format!("'{name}'")))?;
            Ok((StringId::new(name), entry))
        };
        value.members().iter().map(read).collect()
    }
    fn fit_inside(value: &mut Json) -> bool {
        let Json::Object(entries) = value else {
            return false;
        };
        entries
            .values_mut()
            .map(T::fit_inside)
            .fold(false, BitOr::bitor)
    }
    fn merge(&mut self, value: &Json, filter: FieldFilter) -> Result<()> {
        let added = Self::from_json(value, filter)?;
        for (name, entry) in added {
            match self.get_mut(&name) {
                Some(known) => known.merge(&value[name.text()], filter)?,
                None => {
                    self.insert(name, entry);
                }
            }
        }
        Ok(())
    }
    fn schema() -> Json {
        json_object! { "type": "object", "additionalProperties": T::schema() }
    }
}

impl<T: FieldValue + Default> FieldValue for Option<T> {
    const KIND: FieldKind = T::KIND;
    fn to_json(&self, filter: FieldFilter) -> Json {
        match self {
            Some(value) => value.to_json(filter),
            None => T::NONE_TEXT.map_or(Json::Null, Json::from),
        }
    }
    fn from_json(value: &Json, filter: FieldFilter) -> Result<Self> {
        if value.is_null() || (T::NONE_TEXT.is_some() && value.as_str() == T::NONE_TEXT) {
            Ok(None)
        } else {
            T::from_json(value, filter).map(Some)
        }
    }
    fn merge(&mut self, value: &Json, filter: FieldFilter) -> Result<()> {
        match (self.as_mut(), Self::from_json(value, filter)?) {
            (Some(known), Some(_)) => known.merge(value, filter)?,
            (_, read) => *self = read,
        }
        Ok(())
    }
    fn schema() -> Json {
        if T::NONE_TEXT.is_some() {
            return T::schema();
        }
        json_object! { "anyOf": vec![T::schema(), json_object! { "type": "null" }] }
    }
    fn fit_inside(value: &mut Json) -> bool {
        T::fit_inside(value)
    }
    fn value_when_set() -> Option<Json> {
        T::NONE_TEXT
            .is_none()
            .then(|| T::default().to_json(FieldFilter::Saved))
    }
}
