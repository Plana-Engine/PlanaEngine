//! Which input actions there are: the engine's and those of the game.

use std::collections::BTreeSet;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::names::describe_unknown_name;
use plana_core::string_id::StringId;
use plana_world::input::actions::InputBindingsParams;
use plana_world::world::World;
use plana_world::world::resources::NoOne;
use plana_world::{InputActions, Resource};

/// The actions that the engine reads, where a game gives them keys: walking, and using what is near.
#[derive(Clone, Copy, Debug, PartialEq, InputActions)]
pub enum EngineInputAction {
    Crouch,
    Interact,
    InteractNext,
    Jump,
    Sprint,
}

fn names_of<A: InputActions>() -> Vec<&'static str> {
    A::ALL.iter().map(|action| action.name()).collect()
}

/// The input actions and axes of the game (GameTypes::input_actions).
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = NoOne)]
pub struct InputActionNames {
    of_game: Vec<&'static str>,
}

impl InputActionNames {
    /// Panics: a mistake here is one in the game's code.
    pub(crate) fn add_game<A: InputActions>(&mut self) {
        assert!(
            self.of_game.is_empty(),
            "the game already registered its input actions; a game has one enum"
        );
        let names = names_of::<A>();
        let of_engine = names_of::<EngineInputAction>();
        if let Some(name) = names.iter().find(|name| of_engine.contains(name)) {
            panic!("input action '{name}' is in EngineInputAction already; read that one");
        }
        self.of_game = names;
    }

    /// Fails on a name of the game without keys, and on keys for a name that nobody has.
    pub fn check(&self, bindings: &InputBindingsParams) -> Result<()> {
        fn names_in(bindings: &InputBindingsParams) -> BTreeSet<&'static str> {
            let contexts = bindings.contexts.values();
            let names = contexts.flat_map(|it| it.actions.keys().chain(it.axes.keys()));
            names.map(|name| StringId::text(*name)).collect()
        }
        let bound = names_in(bindings);
        if let Some(name) = self.of_game.iter().find(|name| !bound.contains(*name)) {
            bail!("the game's input action '{name}' is in no context of input_bindings");
        }
        let of_engine = names_in(&InputBindingsParams::default());
        let known: Vec<_> = [&self.of_game[..], &names_of::<EngineInputAction>()].concat();
        let mut unknown = bound.difference(&of_engine);
        if let Some(name) = unknown.find(|name| !known.contains(*name)) {
            let problem = describe_unknown_name("input action", name, &known);
            bail!("{problem}; a game adds its own to the enum it gives GameTypes::input_actions");
        }
        Ok(())
    }
}

pub(crate) fn register_input_names(world: &mut World) {
    world.set_resource(InputActionNames::default());
}
