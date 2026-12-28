//! A game whose rules are the scripts in its `content/scripts/`.

use std::cell::RefCell;
use std::path::{Path, PathBuf};
use std::rc::Rc;

use mlua::{Function, Lua, Table, Value};
use plana_core::error::{Error, ErrorCode, Result};
use plana_gameplay::game::{Game, GameSystem, GameSystems, GameTypes};
use plana_gameplay::game_state::ScriptState;
use plana_gameplay::player_character_input::apply_player_character_input;
use plana_world::scripted::ScriptSystem;
use plana_world::system::SystemStage;
use plana_world::world::World;
use rustc_hash::FxHashMap;

use crate::definitions::{Definitions, SharedDefinitions, make_plana};
use crate::engine_types::EngineTypes;
use crate::running::Running;
use crate::systems::{SystemDefinition, When};
use crate::values::script_error;

pub const SCRIPT_SUFFIX: &str = ".luau";

pub fn scripts_folder(game: &Path) -> PathBuf {
    game.join("content/scripts")
}

pub struct LuauGame {
    name: &'static str,
    lua: Lua,
    running: Rc<Running>,
    definitions: SharedDefinitions,
}

fn list_scripts(folder: &Path) -> Vec<String> {
    let files = std::fs::read_dir(folder).into_iter().flatten().flatten();
    let names = files.map(|file| file.file_name().to_string_lossy().into_owned());
    let names = names.filter_map(|name| Some(name.strip_suffix(SCRIPT_SUFFIX)?.to_owned()));
    let mut names: Vec<_> = names.collect();
    names.sort();
    names
}

enum Module {
    BeingRead,
    Read(Value),
}

/// `require("./doors")` gives what `doors.luau` in the same folder returns; every script runs once.
fn make_require(lua: &Lua, folders: Vec<PathBuf>) -> mlua::Result<Function> {
    let modules: RefCell<FxHashMap<PathBuf, Module>> = RefCell::default();
    lua.create_function(move |lua, path: String| {
        let name = path.rsplit('/').next().unwrap_or_default();
        let file = format!("{name}{SCRIPT_SUFFIX}");
        let is_test = path.starts_with("../");
        // Tests lie in tests/ and require "../content/scripts/<name>".
        let known = if is_test {
            path == format!("../content/scripts/{name}")
        } else {
            path == format!("./{name}")
        };
        let place = folders.iter().map(|folder| folder.join(&file));
        let place = place.into_iter().find(|place| place.is_file());
        let Some(place) = place.filter(|_| known) else {
            return Err(script_error(format!(
                "require(\"{path}\"): no such script; one of the same folder is required as \"./name\""
            )));
        };
        match modules.borrow().get(&place) {
            Some(Module::Read(value)) => return Ok(value.clone()),
            Some(Module::BeingRead) => {
                return Err(script_error(format!(
                    "require(\"{path}\"): the two scripts require each other; move what both need into a third"
                )));
            }
            None => {}
        }
        let text = std::fs::read(&place).map_err(script_error)?;
        modules.borrow_mut().insert(place.clone(), Module::BeingRead);
        let chunk = lua.load(text).set_name(format!("@{file}"));
        let value: Value = chunk.eval()?;
        modules.borrow_mut().insert(place, Module::Read(value.clone()));
        Ok(value)
    })
}

/// Takes away what differs from run to run and from machine to machine.
fn remove_what_breaks_replays(lua: &Lua) -> mlua::Result<()> {
    let globals = lua.globals();
    for name in [
        "os",
        "debug",
        "loadstring",
        "getfenv",
        "setfenv",
        "collectgarbage",
        "gcinfo",
        "newproxy",
        "coroutine",
    ] {
        globals.set(name, Value::Nil)?;
    }
    let math: Table = globals.get("math")?;
    for name in ["random", "randomseed"] {
        math.set(name, Value::Nil)?;
    }
    let print = lua.create_function(|lua, values: mlua::Variadic<Value>| {
        let texts: mlua::Result<Vec<_>> = values.iter().map(Value::to_string).collect();
        let place = lua.inspect_stack(1, |caller| {
            let file = caller.source().short_src.map(std::borrow::Cow::into_owned);
            let file = file.unwrap_or_default();
            format!("{file}:{}", caller.current_line().unwrap_or(0))
        });
        log::info!("{}: {}", place.unwrap_or_default(), texts?.join(" "));
        Ok(())
    })?;
    globals.set("print", print)
}

impl LuauGame {
    /// Reads all scripts of the game in this folder.
    pub fn load(name: &str, game: &Path, engine: &EngineTypes) -> Result<Self> {
        let wrong = |error: mlua::Error| Error::new(ErrorCode::InvalidData, first_lines(&error));
        let lua = Lua::new();
        let running = Rc::new(Running::default());
        let definitions = Rc::new(RefCell::new(Definitions::default()));
        lua.set_app_data(running.clone());
        let folder = scripts_folder(game);
        let read = || {
            let globals = lua.globals();
            remove_what_breaks_replays(&lua)?;
            globals.set(
                "plana",
                make_plana(&lua, &definitions, &Rc::new(engine.clone()))?,
            )?;
            let folders = vec![folder.clone(), game.join("tests")];
            let require = make_require(&lua, folders)?;
            globals.set("require", require.clone())?;
            globals.set_readonly(true);
            Running::limit_steps(&lua);
            for script in list_scripts(&folder) {
                require.call::<Value>(format!("./{script}"))?;
            }
            mlua::Result::Ok(())
        };
        read().map_err(wrong)?;
        for system in &definitions.borrow().systems {
            let system = system.borrow();
            if system.run.is_none() && system.when != When::CharacterInput {
                let message = format!("system '{}' has no function: call system:run", system.name);
                return Err(Error::new(ErrorCode::InvalidData, message));
            }
        }
        definitions.borrow_mut().closed = true;
        Ok(Self {
            name: Box::leak(name.into()),
            lua,
            running,
            definitions,
        })
    }

    /// For the tests of the game, which are scripts too.
    pub fn lua(&self) -> &Lua {
        &self.lua
    }
    pub fn component_names(&self) -> Vec<&'static str> {
        let definitions = self.definitions.borrow();
        definitions
            .components
            .iter()
            .map(|of| of.info.name)
            .collect()
    }
}

/// The message and the lines of the scripts, without those of the engine's own functions.
pub fn first_lines(error: &mlua::Error) -> String {
    let text = error.to_string();
    let lines = text.lines().filter(|line| {
        let line = line.trim();
        !line.is_empty() && !line.contains("[C]:") && line != "stack traceback:"
    });
    let mut lines: Vec<_> = lines.collect();
    lines.dedup();
    lines.join("\n  ")
}

fn run_system(running: &Running, system: usize, name: &str, run: &Function, world: &mut World) {
    let done = running.lend(world, system, || run.call::<()>(()));
    if let Err(error) = done {
        running.log_error(&format!("system '{name}': {}", first_lines(&error)));
    }
}

impl Game for LuauGame {
    fn name(&self) -> &'static str {
        self.name
    }

    fn register_types(&self, types: &mut GameTypes) {
        let definitions = self.definitions.borrow();
        let world = types.world_of_scripts();
        for of in &definitions.components {
            world.register_script_component(of);
        }
        for &(of, on_scene_load) in &definitions.resources {
            world.register_script_resource(of, on_scene_load);
        }
        for of in &definitions.tunings {
            world.register_script_tuning(of);
        }
        for of in &definitions.messages {
            world.register_script_message(of);
        }
        if let Some(&initial) = definitions.states.first() {
            types.named_states(definitions.states.clone(), initial);
            if !definitions.pauses.is_empty() {
                types.named_pauses(definitions.pauses.clone());
            }
        }
        for (state, screen) in &definitions.screens {
            types.screen(ScriptState(*state), screen.clone());
        }
        for name in &definitions.ui_actions {
            types.ui_action(name);
        }
        for name in &definitions.interaction_actions {
            types.interaction_action(name);
        }
    }

    fn add_systems(&self, systems: &mut GameSystems) {
        for (place, system) in self.definitions.borrow().systems.iter().enumerate() {
            let definition = system.borrow();
            let system = self.add_system(systems, place, &definition);
            finish_system(system, &definition, self.name);
        }
    }
}

impl LuauGame {
    fn add_system<'a>(
        &self,
        systems: &'a mut GameSystems,
        place: usize,
        definition: &SystemDefinition,
    ) -> GameSystem<'a> {
        if definition.when == When::CharacterInput {
            return systems.add(SystemStage::Input, apply_player_character_input);
        }
        let run = definition.run.clone().expect("checked by load");
        let running = self.running.clone();
        let name = definition.name.clone();
        let script = ScriptSystem {
            access: definition.access.clone(),
            run: move |world: &mut _| run_system(&running, place, &name, &run, world),
        };
        match definition.when {
            When::InStage(stage) => systems.add(stage, script),
            When::Entered(state) => systems.on_enter(ScriptState(state), script),
            When::Left(state) => systems.on_exit(ScriptState(state), script),
            When::PlayerJoined | When::CharacterInput => systems.on_player_joined(script),
        }
    }
}

fn finish_system(mut system: GameSystem, definition: &SystemDefinition, game: &str) {
    // The systems of the engine are named with their module, as in "physics.step".
    let full = |name: &String| {
        if name.contains('.') {
            name.clone()
        } else {
            format!("{game}.{name}")
        }
    };
    system = system.named(&definition.name);
    for name in &definition.after {
        system = system.after(&*full(name));
    }
    for name in &definition.before {
        system = system.before(&*full(name));
    }
    if let Some(state) = definition.only_in {
        system.only_in(ScriptState(state));
    }
}
