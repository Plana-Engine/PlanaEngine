//! What a system of a script may touch while it runs: the world, lent to the Luau functions for that time.

use std::cell::{Cell, Ref, RefCell, RefMut};
use std::collections::BTreeSet;

use mlua::{AnyUserData, Lua, Result, Value, VmState};
use plana_core::uuid::Uuid;
use plana_world::entity::EntityRef;
use plana_world::world::World;
use rustc_hash::FxHashMap;

use crate::values::{Entity, script_error};

/// Function calls and loop turns of one system in one tick. Counted, not timed, so that every machine stops at the same
/// place.
const MOST_STEPS: u64 = 20_000_000;

#[derive(Default)]
pub struct Running {
    /// The game's world while something runs, else an empty one.
    world: RefCell<World>,
    /// The system that runs: its place in the list of systems.
    system: Cell<Option<usize>>,
    /// Goes on with every run, so that a value kept from an earlier one is known.
    run: Cell<u64>,
    steps: Cell<u64>,
    entities: RefCell<FxHashMap<Uuid, AnyUserData>>,
    /// Errors that the log has already.
    logged: RefCell<BTreeSet<String>>,
}

/// Gives the world back, also when a function of the engine panics.
struct Lent<'a> {
    running: &'a Running,
    world: &'a mut World,
}
impl Drop for Lent<'_> {
    fn drop(&mut self) {
        std::mem::swap(self.world, &mut self.running.world.borrow_mut());
        self.running.system.set(None);
        self.running.entities.borrow_mut().clear();
    }
}

impl Running {
    /// Runs `body` with the world in reach of the script's functions.
    pub fn lend<T>(&self, world: &mut World, system: usize, body: impl FnOnce() -> T) -> T {
        std::mem::swap(world, &mut self.world.borrow_mut());
        self.system.set(Some(system));
        self.run.set(self.run.get() + 1);
        self.steps.set(0);
        let _lent = Lent {
            running: self,
            world,
        };
        body()
    }

    pub fn limit_steps(lua: &Lua) {
        lua.set_interrupt(|lua| {
            let running = lua.app_data_ref::<std::rc::Rc<Self>>();
            if let Some(running) = running {
                let steps = running.steps.get() + 1;
                running.steps.set(steps);
                if steps > MOST_STEPS && running.system.get().is_some() {
                    return Err(script_error("the system does not end: it loops for ever"));
                }
            }
            Ok(VmState::Continue)
        });
    }

    pub fn run(&self) -> u64 {
        self.run.get()
    }

    /// `owner`: the system that asked for what is used now.
    pub fn check_system(&self, owner: usize, what: &str) -> Result<()> {
        match self.system.get() {
            Some(system) if system == owner => Ok(()),
            Some(_) => Err(script_error(format!(
                "{what} belongs to another system: each system asks for what it uses with its own system:query, \
                 system:read, ..."
            ))),
            None => Err(script_error(format!(
                "{what} is used while no system runs: use it inside the function given to system:run"
            ))),
        }
    }

    /// For a value that was read in `run`.
    pub fn check_run(&self, run: u64, what: &str) -> Result<()> {
        if self.system.get().is_some() && self.run.get() == run {
            return Ok(());
        }
        Err(script_error(format!(
            "this {what} was kept from an earlier tick: keep the Entity in a component and ask for it again"
        )))
    }

    pub fn world(&self) -> Ref<'_, World> {
        self.world.borrow()
    }
    pub fn world_mut(&self) -> RefMut<'_, World> {
        self.world.borrow_mut()
    }

    pub fn entity_to_lua(&self, lua: &Lua, entity: EntityRef) -> Result<Value> {
        let mut entities = self.entities.borrow_mut();
        if let Some(known) = entities.get(&entity.id) {
            return Ok(Value::UserData(known.clone()));
        }
        let made = lua.create_userdata(Entity(entity))?;
        entities.insert(entity.id, made.clone());
        Ok(Value::UserData(made))
    }

    /// A system fails in every tick with the same error, which is worth one line.
    pub fn log_error(&self, message: &str) {
        if self.logged.borrow_mut().insert(message.to_owned()) {
            log::error!("{message}");
        }
    }
}
