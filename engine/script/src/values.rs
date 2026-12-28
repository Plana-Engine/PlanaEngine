//! How the values of fields look in a script. Numbers, texts and booleans are Luau's own; a `Vec3` is a `vector`, a
//! rotation a `vector` of degrees (pitch, yaw, roll) as in the JSON files, a link to an entity an `Entity` or `nil`.

use mlua::{
    AnyUserData, FromLua, Lua, MetaMethod, Result, Table, UserData, UserDataFields,
    UserDataMethods, Value, Vector,
};
use plana_core::json::Json;
use plana_core::math::{Quat, Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg};
use plana_core::reflect::{FieldInfo, FieldKind, TypeInfo};
use plana_core::uuid::Uuid;
use plana_world::entity::EntityRef;

use crate::running::Running;

pub fn script_error(error: impl std::fmt::Display) -> mlua::Error {
    mlua::Error::runtime(error.to_string())
}

/// One userdata for each entity while a system runs, so that `==` and table keys work.
#[derive(Clone, Copy)]
pub struct Entity(pub EntityRef);
impl UserData for Entity {
    fn add_fields<F: UserDataFields<Self>>(fields: &mut F) {
        fields.add_field_method_get("Id", |_, this| Ok(this.0.id.to_string()));
    }
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_meta_function(MetaMethod::Eq, |_, (a, b): (AnyUserData, AnyUserData)| {
            let (a, b) = (a.borrow::<Self>(), b.borrow::<Self>());
            Ok(matches!((a, b), (Ok(a), Ok(b)) if a.0 == b.0))
        });
        methods.add_meta_method(MetaMethod::ToString, |_, this, ()| {
            Ok(format!("Entity({})", this.0.id))
        });
    }
}

/// The entity that a script gave, or an error that says what it gave.
pub fn entity_of(value: &Value) -> Result<EntityRef> {
    let entity = value.as_userdata().and_then(|held| {
        let entity = held.borrow::<Entity>().ok()?;
        Some(entity.0)
    });
    entity.ok_or_else(|| script_error(format!("expected an Entity, got {}", describe(value))))
}

fn describe(value: &Value) -> String {
    match value {
        Value::UserData(held) => held
            .type_name()
            .map_or("a userdata".to_owned(), |name| name.to_string_lossy()),
        Value::String(text) => format!("the text \"{}\"", text.to_string_lossy()),
        Value::Nil => "nil".to_owned(),
        other => format!("a {}", other.type_name()),
    }
}

/// A place in the world, in float64. The difference of two is a `vector`.
#[derive(Clone, Copy)]
pub struct Position(pub WorldPosition);
impl UserData for Position {
    fn add_fields<F: UserDataFields<Self>>(fields: &mut F) {
        fields.add_field_method_get("x", |_, this| Ok(this.0.x));
        fields.add_field_method_get("y", |_, this| Ok(this.0.y));
        fields.add_field_method_get("z", |_, this| Ok(this.0.z));
    }
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_meta_method(MetaMethod::Sub, |_, this, other: Value| {
            if other.is_vector() {
                let message = "a WorldPosition minus a vector: add the negated vector instead";
                return Err(script_error(message));
            }
            let offset = this.0.offset_from(position_of(&other)?);
            Ok(vector_of(offset.as_vec3()))
        });
        methods.add_meta_method(MetaMethod::Add, |_, this, offset: Vector| {
            Ok(Self(WorldPosition {
                x: this.0.x + f64::from(offset.x()),
                y: this.0.y + f64::from(offset.y()),
                z: this.0.z + f64::from(offset.z()),
            }))
        });
        methods.add_meta_method(MetaMethod::Eq, |_, this, other: Value| {
            Ok(position_of(&other).is_ok_and(|other| other == this.0))
        });
        methods.add_meta_method(MetaMethod::ToString, |_, this, ()| {
            Ok(format!("({}, {}, {})", this.0.x, this.0.y, this.0.z))
        });
        methods.add_method("distance_to", |_, this, other: Value| {
            Ok(this.0.distance_to(position_of(&other)?))
        });
        methods.add_method("horizontal_distance_to", |_, this, other: Value| {
            let other = position_of(&other)?;
            Ok((this.0.x - other.x).hypot(this.0.z - other.z))
        });
    }
}

pub fn position_of(value: &Value) -> Result<WorldPosition> {
    if let Value::Vector(place) = value {
        return Ok(WorldPosition {
            x: f64::from(place.x()),
            y: f64::from(place.y()),
            z: f64::from(place.z()),
        });
    }
    let held = value
        .as_userdata()
        .and_then(|held| held.borrow::<Position>().ok());
    held.map(|held| held.0)
        .ok_or_else(|| script_error(format!("expected a WorldPosition, got {}", describe(value))))
}

pub fn vector_of(value: Vec3) -> Vector {
    Vector::new(value.x, value.y, value.z)
}
pub fn vec3_of(value: Vector) -> Vec3 {
    Vec3::new(value.x(), value.y(), value.z())
}
pub fn rotation_of(degrees: Vector) -> Quat {
    quat_from_pitch_yaw_roll_deg(vec3_of(degrees))
}

fn numbers<const COUNT: usize>(value: &Json) -> Option<[f64; COUNT]> {
    let mut numbers = [0.0; COUNT];
    let elements = value.elements();
    if elements.len() != COUNT {
        return None;
    }
    for (number, element) in numbers.iter_mut().zip(elements) {
        *number = element.as_f64()?;
    }
    Some(numbers)
}

/// A list or a map from the world is a copy, so it is read-only: a change would be lost.
fn read_only(table: Table) -> Value {
    table.set_readonly(true);
    Value::Table(table)
}

fn any_to_lua(lua: &Lua, value: &Json) -> Result<Value> {
    Ok(match value {
        Json::Null => Value::Nil,
        Json::Bool(value) => Value::Boolean(*value),
        Json::Integer(value) => Value::Number(*value as f64),
        Json::Unsigned(value) => Value::Number(*value as f64),
        Json::Number(value) => Value::Number(*value),
        Json::String(text) => Value::String(lua.create_string(text)?),
        Json::Array(elements) => {
            let table = lua.create_table_with_capacity(elements.len(), 0)?;
            for element in elements {
                table.raw_push(any_to_lua(lua, element)?)?;
            }
            read_only(table)
        }
        Json::Object(members) => {
            let table = lua.create_table()?;
            for (key, member) in members {
                table.raw_set(key.as_str(), any_to_lua(lua, member)?)?;
            }
            read_only(table)
        }
    })
}

fn kind_to_lua(
    lua: &Lua,
    running: &Running,
    (kind, element_kind): (FieldKind, FieldKind),
    element_type: Option<&'static TypeInfo>,
    value: &Json,
) -> Result<Value> {
    if value.is_null() {
        return Ok(Value::Nil);
    }
    Ok(match kind {
        FieldKind::Vec2 => numbers::<2>(value).map_or(Value::Nil, |[x, y]| {
            Value::Vector(Vector::new(x as f32, y as f32, 0.0))
        }),
        FieldKind::Vec3 | FieldKind::Quat => numbers::<3>(value).map_or(Value::Nil, |[x, y, z]| {
            Value::Vector(Vector::new(x as f32, y as f32, z as f32))
        }),
        FieldKind::WorldPosition => match numbers::<3>(value) {
            Some([x, y, z]) => {
                Value::UserData(lua.create_userdata(Position(WorldPosition { x, y, z }))?)
            }
            None => Value::Nil,
        },
        FieldKind::EntityRef => match value.as_str().and_then(Uuid::parse) {
            Some(uuid) if uuid != Uuid::NIL => running.entity_to_lua(lua, EntityRef::to(uuid))?,
            _ => Value::Nil,
        },
        FieldKind::Array => {
            let table = lua.create_table_with_capacity(value.elements().len(), 0)?;
            for element in value.elements() {
                let element = if let Some(info) = element_type {
                    read_only(fields_to_lua(lua, running, info, element)?)
                } else {
                    let kinds = (element_kind, FieldKind::I32);
                    kind_to_lua(lua, running, kinds, None, element)?
                };
                table.raw_push(element)?;
            }
            read_only(table)
        }
        _ => any_to_lua(lua, value)?,
    })
}

pub fn field_to_lua(
    lua: &Lua,
    running: &Running,
    field: &FieldInfo,
    value: &Json,
) -> Result<Value> {
    let kinds = (field.kind, field.element_kind);
    // An optional text or name that is not set is written as "".
    let is_unset_name = field.kind == FieldKind::StringId && value.as_str() == Some("");
    if is_unset_name {
        return Ok(Value::Nil);
    }
    kind_to_lua(lua, running, kinds, (field.element_type)(), value)
}

/// All fields of a value of the type, as a table of its own.
pub fn fields_to_lua(lua: &Lua, running: &Running, info: &TypeInfo, value: &Json) -> Result<Table> {
    let table = lua.create_table()?;
    for field in &info.fields {
        if let Some(value) = value.get(field.key) {
            table.raw_set(field.key, field_to_lua(lua, running, field, value)?)?;
        }
    }
    Ok(table)
}

/// `kind`: of the field that takes the value, when it is known.
fn to_json(value: &Value, kind: Option<FieldKind>) -> Result<Json> {
    const LARGEST_EXACT: f64 = 9_007_199_254_740_992.0;
    Ok(match value {
        Value::Nil => Json::Null,
        Value::Boolean(value) => Json::from(*value),
        Value::Integer(value) => Json::from(*value),
        Value::Number(value) if !value.is_finite() => {
            return Err(script_error(format!("{value} is no number to keep")));
        }
        Value::Number(value) if value.fract() == 0.0 && value.abs() < LARGEST_EXACT => {
            Json::from(*value as i64)
        }
        Value::Number(value) => Json::from(*value),
        Value::String(text) => Json::from(&*text.to_string_lossy()),
        Value::Vector(value) if kind == Some(FieldKind::Vec2) => {
            Json::from(vec![value.x(), value.y()])
        }
        Value::Vector(value) => Json::from(vec![value.x(), value.y(), value.z()]),
        Value::UserData(held) => {
            if let Ok(entity) = held.borrow::<Entity>() {
                Json::from(entity.0.id.to_string())
            } else if let Ok(place) = held.borrow::<Position>() {
                Json::from(vec![place.0.x, place.0.y, place.0.z])
            } else {
                return Err(script_error(format!("{} is no value", describe(value))));
            }
        }
        Value::Table(table) => {
            let is_list = table.raw_len() > 0
                || (table.is_empty() && kind.is_none_or(|kind| kind != FieldKind::Object));
            if is_list {
                let elements = table.sequence_values::<Value>();
                let elements = elements.map(|element| to_json(&element?, None));
                Json::Array(elements.collect::<Result<_>>()?)
            } else {
                let mut object = Json::object();
                for pair in table.pairs::<String, Value>() {
                    let (key, value) = pair?;
                    object.set(&key, to_json(&value, None)?);
                }
                object
            }
        }
        other => return Err(script_error(format!("{} is no value", describe(other)))),
    })
}

pub fn field_from_lua(field: &FieldInfo, value: &Value) -> Result<Json> {
    to_json(value, Some(field.kind))
}

/// The fields that a script gave for a value of the type. A name that the type does not have goes along, so that who
/// takes the fields refuses it.
pub fn fields_from_lua(info: &TypeInfo, fields: Option<&Table>) -> Result<Json> {
    let mut object = Json::object();
    let Some(fields) = fields else {
        return Ok(object);
    };
    for pair in fields.pairs::<String, Value>() {
        let (key, value) = pair?;
        let kind = info.find_field(&key).map(|field| field.kind);
        object.set(&key, to_json(&value, kind)?);
    }
    Ok(object)
}

/// For a value given to `plana.component` and its like, whose type follows from it.
pub fn any_from_lua(value: &Value) -> Result<Json> {
    to_json(value, None)
}

impl FromLua for Position {
    fn from_lua(value: Value, _: &Lua) -> Result<Self> {
        position_of(&value).map(Self)
    }
}
impl FromLua for Entity {
    fn from_lua(value: Value, _: &Lua) -> Result<Self> {
        entity_of(&value).map(Self)
    }
}
