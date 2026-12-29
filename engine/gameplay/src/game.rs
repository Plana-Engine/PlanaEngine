//! What a game gives the engine: its types and its systems.

use plana_core::asset_path::UiScreenPath;
use plana_core::reflect::{NamedEnum, Reflect};
use plana_core::string_id::StringId;
use plana_world::Component;
use plana_world::input::actions::{InputActions, InputAxes};
use plana_world::pool::Open;
use plana_world::scheduler::Scheduler;
use plana_world::system::{Stage, System, SystemRef, SystemStage, WhilePaused};
use plana_world::view_model::{ViewFn, ViewModel};
use plana_world::world::params::SystemFn;
use plana_world::world::{GameResource, Message, Request, Tuning, TuningOwner, World};

use crate::game_state::{
    APPLY_PAUSE_EXIT, APPLY_STATE_ENTER, APPLY_STATE_EXIT, GameState, StateScreenItem,
    change_game_state, despawn_on_exit, state_name,
};
use crate::input_names::InputActionNames;
use crate::interaction::{add_interaction_action_name, place_interaction_rule};
use crate::player_spawn::end_player_joins;
use crate::ui::{UiActions, register_ui_actions};

pub trait Game {
    /// The name of its crate and of its folder in `samples/`, and the first part of its systems' names.
    fn name(&self) -> &'static str;
    fn register_types(&self, types: &mut GameTypes);
    fn add_systems(&self, systems: &mut GameSystems);
}

/// Registers what a game adds to the world. A mistake here is one in the game's code, so it panics.
pub struct GameTypes<'w> {
    world: &'w mut World,
}

impl<'w> GameTypes<'w> {
    pub fn new(world: &'w mut World) -> Self {
        Self { world }
    }

    pub fn component<T: Component>(&mut self) {
        self.world.register::<T>();
    }
    pub fn resource<T: GameResource>(&mut self) {
        self.world.register_game_resource::<T>();
    }
    pub fn message<T: Message>(&mut self) {
        self.world.register_message::<T>();
    }
    pub fn request<T: Request>(&mut self) {
        self.world.register_request::<T>();
    }
    pub fn tuning<T: Tuning + Reflect>(&mut self) {
        self.world.register_tuning::<T>(TuningOwner::Game);
    }
    /// What the controls of screens ask for; systems read it as `Actions<T>`.
    pub fn ui_actions<T: UiActions>(&mut self) {
        register_ui_actions::<T>(self.world).unwrap_or_else(|problem| panic!("{problem}"));
    }
    /// What screens bind, by the function that makes it: `view_model(bag_view_model)`.
    pub fn view_model<T: ViewModel, Params>(&mut self, make: impl ViewFn<T, Params>) {
        self.world.register_view_model(make);
    }

    /// Every button that the game gives keys in input_bindings.
    pub fn input_actions<A: InputActions>(&mut self) {
        self.input_names().add_actions::<A>();
    }
    /// Every axis and 2D axis in input_bindings.
    pub fn input_axes<A: InputAxes>(&mut self) {
        self.input_names().add_axes::<A>();
    }
    fn input_names(&mut self) -> &mut InputActionNames {
        let names = self.world.resource_mut::<InputActionNames>();
        names.expect("register_input_names sets the names")
    }

    /// An action that an `Interactable` of the game's content offers, such as "open".
    pub fn interaction_action(&mut self, name: &str) {
        add_interaction_action_name(self.world, name).unwrap_or_else(|problem| panic!("{problem}"));
    }

    /// The states of the game's flow. Every scene begins in `default`, so it is the state in which a level is played;
    /// a scene that begins in another one, such as the title, holds an `InitialGameState`.
    pub fn states<S: NamedEnum>(&mut self, default: S) {
        assert!(
            self.world.resource::<GameState>().is_none(),
            "the game already registered its game state; a game has one"
        );
        self.world.set_resource(GameState {
            states: names_of::<S>(),
            default: state_name(default),
            ..GameState::default()
        });
    }

    /// The game's pauses (menu, settings), an enum of their own. While one is on, only the systems added
    /// `during_state` of it run.
    pub fn pauses<P: NamedEnum>(&mut self) {
        let state = self.game_state();
        assert!(
            state.pause_states.is_empty(),
            "the game already registered its pause states; a game has one enum"
        );
        let names = names_of::<P>();
        if let Some(name) = names.iter().find(|&&name| state.has(name)) {
            panic!("'{name}' names a game state and a pause; systems are added by that name");
        }
        state.pause_states = names;
    }

    /// The screen is open while the game is in the state or pause.
    pub fn screen(&mut self, state: impl NamedEnum, screen: UiScreenPath) {
        let name = state_name(state);
        let state = self.game_state();
        assert!(
            state.has(name) || state.has_pause(name),
            "'{name}' is no state or pause of the game; register its enum (states, pauses) first"
        );
        assert!(
            state.screen_of(name).is_none(),
            "'{name}' already has a screen; a state has one"
        );
        state.screens.push(StateScreenItem {
            state: name,
            screen,
        });
    }

    fn game_state(&mut self) -> &mut GameState {
        self.world
            .resource_mut()
            .expect("a pause and a screen belong to a game state; register the states first")
    }
}

fn names_of<S: NamedEnum>() -> Vec<StringId> {
    let names: Vec<_> = S::ALL.iter().map(|(name, _)| StringId::new(name)).collect();
    assert!(
        !names.is_empty(),
        "a game state enum needs at least one state"
    );
    names
}

/// Adds the systems of a game. What is wrong with one shows in `Scheduler::build`.
pub struct GameSystems<'a> {
    systems: &'a mut Scheduler,
    game: &'a str,
    states: GameState,
    last_interaction_rule: Option<String>,
}

impl<'a> GameSystems<'a> {
    pub fn new(systems: &'a mut Scheduler, world: &World, game: &'a str) -> Self {
        Self {
            systems,
            game,
            states: world.resource().cloned().unwrap_or_default(),
            last_interaction_rule: None,
        }
    }

    /// Its `add` adds systems that run only during the state or pause, or one of several:
    /// `during_state([Flow::Won, Flow::Lost])`. A state does not go on while a pause is over it, but in a multiplayer
    /// game, which nobody can stop, it does.
    pub fn during_state<Kind>(&mut self, states: impl StateList<Kind>) -> StateSystems<'_, 'a> {
        StateSystems {
            systems: self,
            names: states.state_names(),
        }
    }

    /// A system that runs in each tick that is not paused.
    pub fn add<Params>(
        &mut self,
        stage: SystemStage,
        run: impl SystemFn<Open, Params>,
    ) -> GameSystem<'_> {
        let system = self.add_named(stage, run);
        if !stage.rules().on_fixed_tick {
            system.system.refuse(format!(
                "is in the per-frame stage {}; game systems run in the fixed-tick stages Input to Animation",
                stage.name()
            ));
        } else if stage == SystemStage::StateTransition {
            system.system.refuse(
                "is in the StateTransition stage, which runs only what on_enter and on_exit add",
            );
        }
        system
    }

    /// Runs in the tick in which the game enters the state or pause. The screen of the state opens by itself.
    pub fn on_enter<Params>(
        &mut self,
        state: impl NamedEnum,
        run: impl SystemFn<Open, Params>,
    ) -> GameSystem<'_> {
        let name = state_name(state);
        let system = self.add_named(SystemStage::StateTransition, run);
        // A pause lives inside its game state: it is entered after that state and left before it.
        system
            .system
            .after(change_game_state)
            .after(APPLY_STATE_EXIT);
        if system.states.has_pause(name) {
            system.system.after(APPLY_STATE_ENTER);
        } else {
            system.system.before(APPLY_STATE_ENTER);
        }
        system.when(vec![name], "Enter", |_, state, name| {
            [state.entered, state.pause_entered].contains(&Some(name))
        })
    }

    /// Runs in the tick in which the game leaves the state or pause, before what is `DespawnOnExit` goes.
    pub fn on_exit<Params>(
        &mut self,
        state: impl NamedEnum,
        run: impl SystemFn<Open, Params>,
    ) -> GameSystem<'_> {
        let name = state_name(state);
        let system = self.add_named(SystemStage::StateTransition, run);
        system
            .system
            .after(change_game_state)
            .before(despawn_on_exit);
        if system.states.has_pause(name) {
            system.system.before(APPLY_PAUSE_EXIT);
        } else {
            system.system.after(APPLY_PAUSE_EXIT);
        }
        system.when(vec![name], "Exit", |_, state, name| {
            [state.exited, state.pause_exited].contains(&Some(name))
        })
    }

    /// Runs in the tick after a player joined: `PlayerSpawns::joining` lists them.
    pub fn on_player_joined<Params>(&mut self, run: impl SystemFn<Open, Params>) -> GameSystem<'_> {
        let system = self.add_named(SystemStage::Input, run);
        system.system.before(end_player_joins);
        system
    }

    /// A system that takes `Offers<T>` and says who may not do what with a `T`. It runs in every tick, in a pause too, for
    /// the prompt; the engine puts it between finding the targets and using them.
    pub fn add_interaction_rule<Params>(&mut self, rule: impl SystemFn<Open, Params>) {
        let previous = self.last_interaction_rule.take();
        let rule = self.add_named(SystemStage::Gameplay, rule).system;
        place_interaction_rule(rule);
        if let Some(previous) = previous {
            rule.after(&*previous);
        }
        let name = rule.name().to_owned();
        self.last_interaction_rule = Some(name);
    }

    fn add_named<Params, Run: SystemFn<Open, Params>>(
        &mut self,
        stage: SystemStage,
        run: Run,
    ) -> GameSystem<'_> {
        const {
            assert!(
                size_of::<Run>() == 0,
                "a system of a game captures no variable: saves and rewinds would miss it, so keep it in a component \
                 or a resource"
            );
        }
        let system = self.systems.add(stage, run);
        let function = system.name().rsplit('.').next().unwrap_or_default();
        let name = format!("{}.{function}", self.game);
        system.named(name);
        GameSystem {
            system,
            game: self.game,
            states: &self.states,
        }
    }
}

/// One state or pause, or several of them: `Flow::Playing`, `[Flow::Won, Flow::Lost]`.
pub trait StateList<Kind> {
    fn state_names(self) -> Vec<StringId>;
}
pub enum OneState {}
impl<S: NamedEnum> StateList<OneState> for S {
    fn state_names(self) -> Vec<StringId> {
        vec![state_name(self)]
    }
}
pub enum SeveralStates {}
impl<S: NamedEnum, const COUNT: usize> StateList<SeveralStates> for [S; COUNT] {
    fn state_names(self) -> Vec<StringId> {
        const { assert!(COUNT > 0, "a system that runs during no state never runs") }
        self.map(state_name).into()
    }
}

/// Adds the systems that run only during some states.
pub struct StateSystems<'s, 'a> {
    systems: &'s mut GameSystems<'a>,
    names: Vec<StringId>,
}

impl StateSystems<'_, '_> {
    pub fn add<Params>(
        &mut self,
        stage: SystemStage,
        run: impl SystemFn<Open, Params>,
    ) -> GameSystem<'_> {
        let system = self.systems.add(stage, run);
        system.when_in(self.names.clone())
    }
}

/// What a game may say about a system it added.
pub struct GameSystem<'a> {
    system: &'a mut System,
    game: &'a str,
    states: &'a GameState,
}

impl GameSystem<'_> {
    /// For a function that is added more than once: "<game>.<name>".
    pub fn named(self, name: &str) -> Self {
        self.system.named(format!("{}.{name}", self.game));
        self
    }
    pub fn after<Kind>(self, system: impl SystemRef<Kind>) -> Self {
        self.system.after(system);
        self
    }
    pub fn before<Kind>(self, system: impl SystemRef<Kind>) -> Self {
        self.system.before(system);
        self
    }
    /// A state can change while a pause is over it, so what runs on a change runs in a pause too.
    fn when_in(self, names: Vec<StringId>) -> Self {
        self.when(names, "In", |world, state, name| {
            let flow = state
                .current
                .filter(|_| !state.is_paused() || !GameState::is_stopped(world));
            [flow, state.pause].contains(&Some(name))
        })
    }

    fn when(
        self,
        names: Vec<StringId>,
        switch: &'static str,
        holds: fn(&World, &GameState, StringId) -> bool,
    ) -> Self {
        let is_known = |name| self.states.has(name) || self.states.has_pause(name);
        if let Some(name) = names.iter().find(|&&name| !is_known(name)) {
            self.system.refuse(format!(
                "runs in game state '{name}', which the game did not register (GameTypes::states, pauses)"
            ));
        }
        let cases: Vec<_> = names.iter().map(|name| name.text()).collect();
        self.system
            .only_in(switch, cases, move |world| {
                world
                    .resource::<GameState>()
                    .is_some_and(|state| names.iter().any(|&name| holds(world, state, name)))
            })
            .in_pause(WhilePaused::RunsInGamePause);
        self
    }
}
