//! The names of the input actions and axes of the game.

use std::collections::BTreeSet;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::names::describe_unknown_name;
use plana_core::string_id::StringId;
use plana_input::actions::{InputBindingsParams, InputContextBindings};
use plana_input::{InputActions, InputAxes};
use plana_world::Resource;
use plana_world::world::World;
use plana_world::world::resources::NoOne;

/// The input actions and axes of the game (GameTypes::input_actions, GameTypes::input_axes).
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = NoOne)]
pub struct InputActionNames {
    actions: Vec<&'static str>,
    axes: Vec<&'static str>,
}

impl InputActionNames {
    /// Panics: a mistake here is one in the game's code.
    pub(crate) fn add_actions<A: InputActions>(&mut self) {
        assert!(
            self.actions.is_empty(),
            "the game already registered its input actions; a game has one enum of them"
        );
        self.actions = A::ALL.iter().map(|action| action.name()).collect();
    }
    pub(crate) fn add_axes<A: InputAxes>(&mut self) {
        assert!(
            self.axes.is_empty(),
            "the game already registered its input axes; a game has one enum of them"
        );
        self.axes = A::ALL.iter().map(|axis| axis.name()).collect();
    }

    /// Fails on a name of the game without a binding, and on a binding for a name that nobody has.
    pub fn check(&self, bindings: &InputBindingsParams) -> Result<()> {
        fn actions(context: &InputContextBindings) -> Vec<StringId> {
            context.actions.keys().copied().collect()
        }
        fn axes(context: &InputContextBindings) -> Vec<StringId> {
            let axes = context.axes.keys().chain(context.axes_2d.keys());
            axes.copied().collect()
        }
        check_names("action", &self.actions, bindings, actions)?;
        check_names("axis", &self.axes, bindings, axes)
    }
}

fn check_names(
    kind: &str,
    of_game: &[&'static str],
    bindings: &InputBindingsParams,
    names: fn(&InputContextBindings) -> Vec<StringId>,
) -> Result<()> {
    let names_in = |bindings: &InputBindingsParams| -> BTreeSet<&'static str> {
        let contexts = bindings.contexts_for_players();
        let names = contexts.flat_map(|(_, context)| names(context));
        names.map(StringId::text).collect()
    };
    let bound = names_in(bindings);
    if let Some(name) = of_game.iter().find(|name| !bound.contains(*name)) {
        bail!("the game's input {kind} '{name}' is in no context of input_bindings");
    }
    let of_engine = names_in(&InputBindingsParams::default());
    let mut unknown = bound.difference(&of_engine);
    if let Some(name) = unknown.find(|name| !of_game.contains(*name)) {
        let problem = describe_unknown_name(&format!("input {kind}"), name, of_game);
        bail!("{problem}; a game adds it to the enum that it registers in register_types");
    }
    Ok(())
}

pub(crate) fn register_input_names(world: &mut World) {
    world.set_resource(InputActionNames::default());
}
