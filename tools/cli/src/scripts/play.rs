//! What a test in Luau does with the game: `play:hold(60, { Keys = { "KeyW" } })`.

use std::cell::{RefCell, RefMut};
use std::path::Path;
use std::rc::Rc;

use mlua::{AnyUserData, Function, Lua, Table, UserData, UserDataMethods, Value, Variadic, Vector};
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::names::describe_unknown_name;
use plana_core::reflect::NamedEnum as _;
use plana_gameplay::game_state::GameState;
use plana_gameplay::player::Players;
use plana_playtest::{Held, Playtest};
use plana_script::{
    LuauGame, TypeRef, entity_of, field_index, fields_from_lua, fields_to_lua, first_lines,
    position_of, running, script_error,
};
use plana_world::components::Transform;
use plana_world::entity::EntityId;

type Tests = Rc<RefCell<Vec<(String, Function)>>>;

/// Runs a file of tests, which only names them.
fn read_tests(lua: &Lua, file: &Path) -> mlua::Result<Tests> {
    let tests = Tests::default();
    let globals = lua.globals();
    globals.set_readonly(false);
    let found = tests.clone();
    let test = lua.create_function(move |_, (name, body): (String, Function)| {
        found.borrow_mut().push((name, body));
        Ok(())
    })?;
    globals.set("test", test)?;
    let check = lua.create_function(|_, values: Variadic<Value>| {
        let holds = !matches!(
            values.first(),
            None | Some(Value::Nil | Value::Boolean(false))
        );
        if holds {
            return Ok(());
        }
        let message = values.get(1).map(Value::to_string).transpose()?;
        Err(script_error(message.unwrap_or("the check failed".into())))
    })?;
    globals.set("check", check)?;
    globals.set_readonly(true);
    let text = std::fs::read(file).map_err(script_error)?;
    let name = file.file_name().unwrap_or_default().to_string_lossy();
    lua.load(text).set_name(format!("@tests/{name}")).exec()?;
    Ok(tests)
}

pub fn list_names(game: &LuauGame, file: &Path) -> Result<Vec<String>> {
    let tests = read_tests(game.lua(), file)
        .map_err(|error| Error::new(ErrorCode::InvalidData, first_lines(&error)))?;
    let names = tests
        .borrow()
        .iter()
        .map(|(name, _)| name.clone())
        .collect();
    Ok(names)
}

pub fn run(game: LuauGame, file: &Path, place: usize) -> std::result::Result<(), String> {
    let lua = game.lua().clone();
    let run = || {
        let tests = read_tests(&lua, file)?;
        let body = tests.borrow()[place].1.clone();
        let play = Rc::new(RefCell::new(Some(Playtest::new(Box::new(game)))));
        let done = body.call::<()>(Play(play.clone()));
        // The world goes now, not when Luau collects the garbage.
        let _ = play.take();
        done
    };
    run().map_err(|error| first_lines(&error))
}

struct Play(Rc<RefCell<Option<Playtest>>>);

impl Play {
    fn get(&self) -> RefMut<'_, Playtest> {
        RefMut::map(self.0.borrow_mut(), |play| {
            play.as_mut().expect("the test still runs")
        })
    }
}

fn resolve(play: &Playtest, entity: &Value) -> mlua::Result<EntityId> {
    let found = play.world.entities().resolve(&entity_of(entity)?);
    found.ok_or_else(|| script_error("the entity is gone"))
}

fn held_keys(held: &Table) -> mlua::Result<Vec<KeyCode>> {
    let mut keys = Vec::new();
    let named: Option<Vec<String>> = held.get("Keys")?;
    for name in named.unwrap_or_default() {
        let known: Vec<_> = KeyCode::ALL.iter().map(|(name, _)| *name).collect();
        let key = KeyCode::from_name(&name);
        keys.push(key.ok_or_else(|| script_error(describe_unknown_name("key", &name, &known)))?);
    }
    Ok(keys)
}

impl UserData for Play {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_method("ticks", |_, this, count: u64| {
            this.get().ticks(count);
            Ok(())
        });
        methods.add_method("hold", |_, this, (ticks, held): (u64, Table)| {
            for pair in held.pairs::<String, Value>() {
                let (key, _) = pair?;
                if !["Keys", "Move", "Look"].contains(&&*key) {
                    let problem = describe_unknown_name("input", &key, &["Keys", "Move", "Look"]);
                    return Err(script_error(problem));
                }
            }
            let keys = held_keys(&held)?;
            let vector = |key| -> mlua::Result<Vec2> {
                let value: Option<Vector> = held.get(key)?;
                Ok(value.map_or(Vec2::ZERO, |value| Vec2::new(value.x(), value.y())))
            };
            let held = Held {
                stick: vector("Move")?,
                look_delta: vector("Look")?,
                keys: &keys,
            };
            this.get().hold(ticks, held);
            Ok(())
        });
        methods.add_method("find", |lua, this, name: String| {
            let play = this.get();
            play.find(&name).map_or(Ok(Value::Nil), |found| {
                running(lua).entity_to_lua(lua, play.world.entities().make_ref(found))
            })
        });
        methods.add_method("character", |lua, this, ()| {
            let play = this.get();
            let players = Players::of(&play.world);
            let player = players.in_slot(0);
            let character = player.and_then(|player| players.controlled_by(player));
            let character = character.ok_or_else(|| script_error("the player has no character"))?;
            running(lua).entity_to_lua(lua, play.world.entities().make_ref(character))
        });
        methods.add_method("state", |_, this, ()| {
            let play = this.get();
            let state = play.world.resource::<GameState>();
            Ok(state
                .and_then(|state| state.current)
                .map(|state| state.text().to_owned()))
        });
        methods.add_method("screens", |_, this, ()| {
            let play = this.get();
            Ok(play
                .open_screens()
                .iter()
                .map(ToString::to_string)
                .collect::<Vec<_>>())
        });
        methods.add_method(
            "send",
            |_, this, (request, fields): (AnyUserData, Table)| {
                let info = request.borrow::<TypeRef>()?.info;
                let fields = fields_from_lua(info, Some(&fields))?;
                let sent = this.get().world.send_request_json(info.name, &fields);
                sent.map_err(script_error)
            },
        );
        methods.add_method("teleport", |_, this, (entity, position): (Value, Value)| {
            let mut play = this.get();
            let entity = resolve(&play, &entity)?;
            let rotation = play.get::<Transform>(entity).rotation;
            play.teleport(entity, position_of(&position)?, rotation);
            Ok(())
        });
        add_data(methods);
    }
}

fn add_data<M: UserDataMethods<Play>>(methods: &mut M) {
    methods.add_method(
        "get",
        |lua, this, (entity, component): (Value, AnyUserData)| {
            let play = this.get();
            let info = component.borrow::<TypeRef>()?.info;
            let place = play.world.find_component(info.name).map_err(script_error)?;
            let Some(entity) = (play.world.entities().resolve(&entity_of(&entity)?))
                .filter(|&entity| play.world.has_component(entity, place))
            else {
                return Ok(None);
            };
            let mut fields = Json::object();
            for (index, field) in info.fields.iter().enumerate() {
                let value = play.world.read_component_field(entity, place, index);
                fields.set(field.key, value.unwrap_or_default());
            }
            let fields = fields_to_lua(lua, &running(lua), info, &fields)?;
            fields.set_readonly(true);
            Ok(Some(fields))
        },
    );
    methods.add_method(
        "set",
        |_, this, (entity, component, fields): (Value, AnyUserData, Table)| {
            let mut play = this.get();
            let info = component.borrow::<TypeRef>()?.info;
            let place = play.world.find_component(info.name).map_err(script_error)?;
            let entity = resolve(&play, &entity)?;
            for (key, value) in members(&fields_from_lua(info, Some(&fields))?) {
                let index = field_index(info, key)?;
                let written = play
                    .world
                    .write_component_field(entity, place, index, value);
                written.map_err(script_error)?;
            }
            Ok(())
        },
    );
    methods.add_method("count", |_, this, component: AnyUserData| {
        let play = this.get();
        let info = component.borrow::<TypeRef>()?.info;
        let place = play.world.find_component(info.name).map_err(script_error)?;
        Ok(play.world.entities_with(&[place]).len())
    });
    methods.add_method("resource", |lua, this, resource: AnyUserData| {
        let play = this.get();
        let info = resource.borrow::<TypeRef>()?.info;
        let mut fields = Json::object();
        for (index, field) in info.fields.iter().enumerate() {
            let value = play.world.read_resource_field(info.name, index);
            fields.set(field.key, value.map_err(script_error)?);
        }
        let fields = fields_to_lua(lua, &running(lua), info, &fields)?;
        fields.set_readonly(true);
        Ok(fields)
    });
    methods.add_method(
        "set_resource",
        |_, this, (resource, fields): (AnyUserData, Table)| {
            let mut play = this.get();
            let info = resource.borrow::<TypeRef>()?.info;
            for (key, value) in members(&fields_from_lua(info, Some(&fields))?) {
                let index = field_index(info, key)?;
                let written = play.world.write_resource_field(info.name, index, value);
                written.map_err(script_error)?;
            }
            Ok(())
        },
    );
}

fn members(fields: &Json) -> Vec<(&str, &Json)> {
    let Json::Object(members) = fields else {
        return Vec::new();
    };
    members
        .iter()
        .map(|(key, value)| (key.as_str(), value))
        .collect()
}
