//! The input actions of the game, and which of them the engine's walking and interaction read.

use std::collections::BTreeSet;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::names::describe_unknown_name;
use plana_core::string_id::StringId;
use plana_world::input::actions::{InputBindingsParams, InputName};
use plana_world::world::World;
use plana_world::world::resources::NoOne;
use plana_world::{InputActions, Resource};

/// Which of the game's actions the characters of its players answer to; `None` = they cannot do it.
#[derive(Clone, Copy, Debug)]
pub struct CharacterActions<A> {
    pub crouch: Option<A>,
    /// Starts what an `Interactable` offers, unless the offer names another input action.
    pub interact: Option<A>,
    /// Selects the next of several offers.
    pub interact_next: Option<A>,
    pub jump: Option<A>,
    pub sprint: Option<A>,
}

impl<A> Default for CharacterActions<A> {
    fn default() -> Self {
        Self {
            crouch: None,
            interact: None,
            interact_next: None,
            jump: None,
            sprint: None,
        }
    }
}

impl<A: InputActions> CharacterActions<A> {
    fn ids(self) -> CharacterActions<StringId> {
        CharacterActions {
            crouch: self.crouch.map(InputName::id),
            interact: self.interact.map(InputName::id),
            interact_next: self.interact_next.map(InputName::id),
            jump: self.jump.map(InputName::id),
            sprint: self.sprint.map(InputName::id),
        }
    }
}

/// The input actions and axes of the game (GameTypes::input_actions).
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = NoOne)]
pub struct InputActionNames {
    of_game: Vec<&'static str>,
    pub(crate) character: CharacterActions<StringId>,
}

impl InputActionNames {
    /// Panics: a mistake here is one in the game's code.
    pub(crate) fn add_game<A: InputActions>(&mut self, character: CharacterActions<A>) {
        assert!(
            self.of_game.is_empty(),
            "the game already registered its input actions; a game has one enum"
        );
        self.of_game = A::ALL.iter().map(|action| action.name()).collect();
        self.character = character.ids();
    }

    /// Fails on a name of the game without keys, and on keys for a name that nobody has.
    pub fn check(&self, bindings: &InputBindingsParams) -> Result<()> {
        fn names_in(bindings: &InputBindingsParams) -> BTreeSet<&'static str> {
            let contexts = bindings.contexts_for_players();
            let names = contexts.flat_map(|(_, it)| it.actions.keys().chain(it.axes.keys()));
            names.map(|name| StringId::text(*name)).collect()
        }
        let bound = names_in(bindings);
        if let Some(name) = self.of_game.iter().find(|name| !bound.contains(*name)) {
            bail!("the game's input action '{name}' is in no context of input_bindings");
        }
        let of_engine = names_in(&InputBindingsParams::default());
        let mut unknown = bound.difference(&of_engine);
        if let Some(name) = unknown.find(|name| !self.of_game.contains(*name)) {
            let problem = describe_unknown_name("input action", name, &self.of_game);
            bail!("{problem}; a game adds it to the enum it gives GameTypes::input_actions");
        }
        Ok(())
    }
}

pub(crate) fn register_input_names(world: &mut World) {
    world.set_resource(InputActionNames::default());
}
