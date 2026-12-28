//! What the scripts of a game define: `plana.component`, `plana.resource`, `plana.system` and the others.

use std::cell::RefCell;
use std::rc::Rc;

use mlua::{AnyUserData, Lua, MetaMethod, Result, Table, UserData, UserDataMethods, Value};
use plana_core::asset_path::UiScreenPath;
use plana_core::json::Json;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::reflect::TypeInfo;
use plana_core::string_id::StringId;
use plana_world::entity::EntityRef;
use plana_world::scripted::{ScriptField, ScriptType};
use plana_world::world::OnSceneLoad;

use crate::engine_types::{EngineTypes, TypeKind};
use crate::handles::add_values;
use crate::systems::{SystemDefinition, SystemHandle, When};
use crate::values::{any_from_lua, position_of, script_error};

pub const FUNCTIONS: [&str; 23] = [
    "component",
    "resource",
    "tuning",
    "message",
    "field",
    "entity_field",
    "text_field",
    "number_field",
    "write",
    "optional",
    "states",
    "pauses",
    "screen",
    "ui_action",
    "interaction_action",
    "system",
    "on_enter",
    "on_exit",
    "on_player_joined",
    "player_character_input",
    "position",
    "forward_of",
    "rotation_toward",
];

/// A type of the engine or of a script, as `plana.Transform` or what `plana.component` gives.
#[derive(Clone, Copy)]
pub struct TypeRef {
    pub kind: TypeKind,
    pub info: &'static TypeInfo,
}
impl UserData for TypeRef {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_meta_method(MetaMethod::ToString, |_, this, ()| Ok(this.info.name));
        methods.add_meta_method(MetaMethod::Index, |_, this, key: String| -> Result<()> {
            Err(script_error(format!(
                "{name} is a type, not a value: ask for its values with system:query({name}) or system:read({name}) to \
                 read .{key}",
                name = this.info.name
            )))
        });
    }
}

/// What a query asks of a component: `plana.write(Door)`, `plana.optional(Door)`.
#[derive(Clone, Copy)]
pub struct Asked {
    pub component: TypeRef,
    pub writes: bool,
    pub optional: bool,
}
impl UserData for Asked {}

pub fn asked_of(value: &Value) -> Result<Asked> {
    if let Some(held) = value.as_userdata() {
        if let Ok(asked) = held.borrow::<Asked>() {
            return Ok(*asked);
        }
        if let Ok(component) = held.borrow::<TypeRef>()
            && matches!(component.kind, TypeKind::Component | TypeKind::EngineState)
        {
            return Ok(Asked {
                component: *component,
                writes: false,
                optional: false,
            });
        }
    }
    let given = type_ref_of(value).map_or_else(
        |_| value.type_name().to_owned(),
        |known| format!("{}, a {:?}", known.info.name, known.kind),
    );
    Err(script_error(format!("expected a component, got {given}")))
}

pub fn type_ref_of(value: &Value) -> Result<TypeRef> {
    let held = value.as_userdata().and_then(|held| {
        let known = held.borrow::<TypeRef>().ok()?;
        Some(*known)
    });
    held.ok_or_else(|| {
        script_error(format!(
            "expected a type such as plana.Transform, got {}",
            value.type_name()
        ))
    })
}

/// A field with more to say about it than its default.
struct DescribedField {
    default: Value,
    kind: Option<UnsetKind>,
    options: Option<Table>,
}
impl UserData for DescribedField {}

/// Of a field whose default is `nil`.
#[derive(Clone, Copy)]
enum UnsetKind {
    Entity,
    Text,
    Number,
}

#[derive(Default)]
pub struct Definitions {
    pub components: Vec<&'static ScriptType>,
    pub resources: Vec<(&'static ScriptType, OnSceneLoad)>,
    pub tunings: Vec<&'static ScriptType>,
    pub messages: Vec<&'static ScriptType>,
    pub states: Vec<StringId>,
    pub pauses: Vec<StringId>,
    pub screens: Vec<(StringId, UiScreenPath)>,
    pub ui_actions: Vec<String>,
    pub interaction_actions: Vec<String>,
    pub systems: Vec<Rc<RefCell<SystemDefinition>>>,
    /// The scripts are read; what they define does not change any more.
    pub closed: bool,
}

pub type SharedDefinitions = Rc<RefCell<Definitions>>;

impl Definitions {
    fn names(&self) -> impl Iterator<Item = &'static str> {
        let resources = self.resources.iter().map(|(of, _)| of);
        let all = (self.components.iter().chain(resources)).chain(&self.messages);
        all.chain(&self.tunings).map(|of| of.info.name)
    }
    pub fn check_state(&self, state: &str) -> Result<StringId> {
        let id = StringId::new(state);
        if self.states.contains(&id) || self.pauses.contains(&id) {
            return Ok(id);
        }
        let known: Vec<_> = (self.states.iter().chain(&self.pauses))
            .map(|state| state.text())
            .collect();
        Err(script_error(format!(
            "'{state}' is no state or pause of the game (known: {}); plana.states and plana.pauses define them, in a \
             script that this one requires",
            known.join(", ")
        )))
    }
}

fn leak(text: &str) -> &'static str {
    // The type lives as long as the program too.
    Box::leak(text.into())
}

fn make_field(key: &str, value: &Value) -> Result<ScriptField> {
    let described = value
        .as_userdata()
        .and_then(|held| held.borrow::<DescribedField>().ok());
    let (default, unset, options) = match &described {
        Some(field) => (&field.default, field.kind, field.options.as_ref()),
        None => (value, None, None),
    };
    let key = leak(key);
    let field = match (unset, default) {
        (Some(UnsetKind::Entity), _) => ScriptField::new::<Option<EntityRef>>(key, &Json::Null),
        (Some(UnsetKind::Text), _) => ScriptField::new::<Option<StringId>>(key, &Json::Null),
        (Some(UnsetKind::Number), _) => ScriptField::new::<Option<f64>>(key, &Json::Null),
        (None, Value::Boolean(value)) => ScriptField::new::<bool>(key, &Json::from(*value)),
        (None, Value::Number(_) | Value::Integer(_)) => {
            ScriptField::new::<f64>(key, &any_from_lua(default)?)
        }
        (None, Value::String(_)) => ScriptField::new::<String>(key, &any_from_lua(default)?),
        (None, Value::Vector(_)) => ScriptField::new::<Vec3>(key, &any_from_lua(default)?),
        (None, Value::Table(_)) => ScriptField::new::<Json>(key, &any_from_lua(default)?),
        (None, other) if position_of(other).is_ok() => {
            ScriptField::new::<WorldPosition>(key, &any_from_lua(default)?)
        }
        (None, _) => {
            return Err(script_error(format!(
                "field {key}: its default must be a number, boolean, text, vector or table, or plana.entity_field(), \
                 plana.text_field() or plana.number_field() for one that starts as nil"
            )));
        }
    };
    let mut field = field.map_err(|error| script_error(format!("field {key}: {error}")))?;
    if let Some(options) = options {
        for pair in options.pairs::<String, Value>() {
            let (option, value) = pair?;
            match (option.as_str(), &value) {
                ("doc", Value::String(text)) => {
                    field.info.description = leak(&text.to_string_lossy());
                }
                ("at_least", Value::Number(_) | Value::Integer(_)) => {
                    field.info.minimum = value.as_f64();
                }
                ("at_most", Value::Number(_) | Value::Integer(_)) => {
                    field.info.maximum = value.as_f64();
                }
                ("transient", Value::Boolean(on)) => field.info.flags.transient = *on,
                _ => {
                    return Err(script_error(format!(
                        "field {key}: unknown option '{option}' (doc = text, at_least = number, at_most = number, \
                         transient = true)"
                    )));
                }
            }
        }
    }
    Ok(field)
}

struct Definer {
    definitions: SharedDefinitions,
    engine: Rc<EngineTypes>,
}

impl Definer {
    fn open(&self) -> Result<std::cell::RefMut<'_, Definitions>> {
        let definitions = self.definitions.borrow_mut();
        if definitions.closed {
            return Err(script_error(
                "types and systems are defined while the scripts are read, not in a system",
            ));
        }
        Ok(definitions)
    }

    fn make_type(&self, name: &str, fields: &Table) -> Result<&'static ScriptType> {
        let is_name = name.starts_with(|first: char| first.is_ascii_alphabetic())
            && (name.bytes()).all(|byte| byte.is_ascii_alphanumeric() || byte == b'_');
        if !is_name {
            return Err(script_error(format!("'{name}' is no name of a type")));
        }
        let is_taken = self.engine.find(name).is_some()
            || self.definitions.borrow().names().any(|taken| taken == name);
        if is_taken {
            return Err(script_error(format!(
                "there is already a type named {name}: take another name"
            )));
        }
        let mut made = Vec::new();
        for pair in fields.pairs::<String, Value>() {
            let (key, value) = pair?;
            let is_pascal = key.starts_with(|first: char| first.is_ascii_uppercase())
                && (key.bytes()).all(|byte| byte.is_ascii_alphanumeric());
            if !is_pascal {
                return Err(script_error(format!(
                    "{name}.{key}: fields are written like in the JSON files, as in OpenAngleDeg"
                )));
            }
            made.push((key.clone(), make_field(&key, &value)?));
        }
        // A table has no order, so the fields come by name.
        made.sort_by(|(a, _), (b, _)| a.cmp(b));
        let fields = made.into_iter().map(|(_, field)| field).collect();
        Ok(ScriptType::new(leak(name), "", fields))
    }
}

/// Makes the table `plana`.
pub fn make_plana(
    lua: &Lua,
    definitions: &SharedDefinitions,
    engine: &Rc<EngineTypes>,
) -> Result<Table> {
    let plana = lua.create_table()?;
    let definer = Rc::new(Definer {
        definitions: definitions.clone(),
        engine: engine.clone(),
    });
    for &(kind, info) in &engine.types {
        plana.set(info.name, TypeRef { kind, info })?;
    }
    add_types(lua, &plana, &definer)?;
    add_flow(lua, &plana, &definer)?;
    add_systems(lua, &plana, &definer)?;
    add_values(lua, &plana)?;

    let asked = |change: fn(&mut Asked) -> Result<()>| {
        lua.create_function(move |_, component: Value| {
            let mut asked = asked_of(&component)?;
            change(&mut asked)?;
            Ok(asked)
        })
    };
    let write = asked(|asked| {
        if asked.component.kind == TypeKind::EngineState {
            return Err(script_error(format!(
                "{} is engine state that only its module writes: send a request instead",
                asked.component.info.name
            )));
        }
        asked.writes = true;
        Ok(())
    })?;
    plana.set("write", write)?;
    let optional = asked(|asked| {
        asked.optional = true;
        Ok(())
    })?;
    plana.set("optional", optional)?;

    let unknown = lua.create_table()?;
    let engine = engine.clone();
    unknown.set(
        "__index",
        lua.create_function(move |_, (_, name): (Value, String)| -> Result<()> {
            Err(script_error(engine.describe_unknown(&name)))
        })?,
    )?;
    plana.set_metatable(Some(unknown))?;
    plana.set_readonly(true);
    Ok(plana)
}

fn add_types(lua: &Lua, plana: &Table, definer: &Rc<Definer>) -> Result<()> {
    let own = definer.clone();
    let component = move |_: &Lua, (name, fields): (String, Table)| {
        let of = own.make_type(&name, &fields)?;
        own.open()?.components.push(of);
        Ok(TypeRef {
            kind: TypeKind::Component,
            info: &of.info,
        })
    };
    plana.set("component", lua.create_function(component)?)?;

    let own = definer.clone();
    let resource = move |_: &Lua, (name, fields, on_scene_load): (String, Table, String)| {
        let on_scene_load = match on_scene_load.as_str() {
            "Reset" => OnSceneLoad::Reset,
            "Keep" => OnSceneLoad::Keep,
            _ => {
                return Err(script_error(
                    "plana.resource(name, fields, on_scene_load): on_scene_load is \"Reset\" or \"Keep\"",
                ));
            }
        };
        let of = own.make_type(&name, &fields)?;
        own.open()?.resources.push((of, on_scene_load));
        Ok(TypeRef {
            kind: TypeKind::Resource,
            info: &of.info,
        })
    };
    plana.set("resource", lua.create_function(resource)?)?;

    let own = definer.clone();
    let tuning = move |_: &Lua, (name, fields): (String, Table)| {
        let is_snake_case = (name.bytes())
            .all(|byte| byte.is_ascii_lowercase() || byte.is_ascii_digit() || byte == b'_');
        if !is_snake_case {
            return Err(script_error(format!(
                "a tuning has the name of its file, in snake_case, not '{name}'"
            )));
        }
        let of = own.make_type(&name, &fields)?;
        own.open()?.tunings.push(of);
        Ok(TypeRef {
            kind: TypeKind::Tuning,
            info: &of.info,
        })
    };
    plana.set("tuning", lua.create_function(tuning)?)?;

    let own = definer.clone();
    let message = move |_: &Lua, (name, fields): (String, Table)| {
        let of = own.make_type(&name, &fields)?;
        own.open()?.messages.push(of);
        Ok(TypeRef {
            kind: TypeKind::Message,
            info: &of.info,
        })
    };
    plana.set("message", lua.create_function(message)?)?;

    let field = |_: &Lua, (default, options): (Value, Option<Table>)| {
        Ok(DescribedField {
            default,
            kind: None,
            options,
        })
    };
    plana.set("field", lua.create_function(field)?)?;
    for (name, kind) in [
        ("entity_field", UnsetKind::Entity),
        ("text_field", UnsetKind::Text),
        ("number_field", UnsetKind::Number),
    ] {
        let field = move |_: &Lua, options: Option<Table>| {
            Ok(DescribedField {
                default: Value::Nil,
                kind: Some(kind),
                options,
            })
        };
        plana.set(name, lua.create_function(field)?)?;
    }
    Ok(())
}

fn add_flow(lua: &Lua, plana: &Table, definer: &Rc<Definer>) -> Result<()> {
    let own = definer.clone();
    let states = move |_: &Lua, names: Vec<String>| {
        let mut definitions = own.open()?;
        if !definitions.states.is_empty() || names.is_empty() {
            let message = "a game calls plana.states once, with at least one state";
            return Err(script_error(message));
        }
        definitions.states = names.iter().map(|name| StringId::new(name)).collect();
        Ok(())
    };
    plana.set("states", lua.create_function(states)?)?;

    let own = definer.clone();
    let pauses = move |_: &Lua, names: Vec<String>| {
        let mut definitions = own.open()?;
        if !definitions.pauses.is_empty() || definitions.states.is_empty() {
            let message = "a game calls plana.pauses once, after plana.states";
            return Err(script_error(message));
        }
        if let Some(both) =
            (names.iter()).find(|name| definitions.states.contains(&StringId::new(name)))
        {
            return Err(script_error(format!("'{both}' names a state and a pause")));
        }
        definitions.pauses = names.iter().map(|name| StringId::new(name)).collect();
        Ok(())
    };
    plana.set("pauses", lua.create_function(pauses)?)?;

    let own = definer.clone();
    let screen = move |_: &Lua, (state, path): (String, String)| {
        let mut definitions = own.open()?;
        let state = definitions.check_state(&state)?;
        if definitions.screens.iter().any(|(known, _)| *known == state) {
            return Err(script_error(format!("'{state}' already has a screen")));
        }
        let path = UiScreenPath::from_text(path);
        definitions.screens.push((state, path));
        Ok(())
    };
    plana.set("screen", lua.create_function(screen)?)?;

    let own = definer.clone();
    let ui_action = move |_: &Lua, name: String| {
        own.open()?.ui_actions.push(name);
        Ok(())
    };
    plana.set("ui_action", lua.create_function(ui_action)?)?;
    let own = definer.clone();
    let interaction_action = move |_: &Lua, name: String| {
        own.open()?.interaction_actions.push(name);
        Ok(())
    };
    plana.set(
        "interaction_action",
        lua.create_function(interaction_action)?,
    )
}

fn add_systems(lua: &Lua, plana: &Table, definer: &Rc<Definer>) -> Result<()> {
    fn add(lua: &Lua, definer: &Definer, name: &str, when: When) -> Result<AnyUserData> {
        let mut definitions = definer.open()?;
        let is_taken = |known: &Rc<RefCell<SystemDefinition>>| known.borrow().name == name;
        if definitions.systems.iter().any(is_taken) {
            return Err(script_error(format!(
                "there is already a system named '{name}'"
            )));
        }
        let place = definitions.systems.len();
        let system = Rc::new(RefCell::new(SystemDefinition::new(name, when)));
        definitions.systems.push(system.clone());
        let definitions = definer.definitions.clone();
        lua.create_userdata(SystemHandle {
            place,
            system,
            definitions,
        })
    }

    let own = definer.clone();
    let system = move |lua: &Lua, (name, stage): (String, String)| {
        add(lua, &own, &name, When::in_stage(&stage)?)
    };
    plana.set("system", lua.create_function(system)?)?;
    let own = definer.clone();
    let on_enter = move |lua: &Lua, (name, state): (String, String)| {
        let state = own.definitions.borrow().check_state(&state)?;
        add(lua, &own, &name, When::Entered(state))
    };
    plana.set("on_enter", lua.create_function(on_enter)?)?;
    let own = definer.clone();
    let on_exit = move |lua: &Lua, (name, state): (String, String)| {
        let state = own.definitions.borrow().check_state(&state)?;
        add(lua, &own, &name, When::Left(state))
    };
    plana.set("on_exit", lua.create_function(on_exit)?)?;
    let own = definer.clone();
    let joined = move |lua: &Lua, name: String| add(lua, &own, &name, When::PlayerJoined);
    plana.set("on_player_joined", lua.create_function(joined)?)?;
    let own = definer.clone();
    let input = move |lua: &Lua, ()| add(lua, &own, "player_character_input", When::CharacterInput);
    plana.set("player_character_input", lua.create_function(input)?)
}
