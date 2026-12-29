//! The state a game is in (its title, a round, its end) and the pause over it.

use log::{error, warn};
use plana_core::asset_path::{ScenePath, UiScreenPath};
use plana_core::reflect::NamedEnum;
use plana_core::string_id::StringId;
use plana_world::components::{GAMEPLAY_WRITE, GameplayKey};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::world::params::{Res, ResMut, Sender, Steering, Taker};
use plana_world::world::{Commands, Entities, Request, World};
use plana_world::{Component, Reflect, Resource};

use crate::multiplayer::{Multiplayer, MultiplayerState};
use crate::player::Player;
use crate::ui::{CloseScreenRequest, OpenScreenRequest};

pub fn state_name(state: impl NamedEnum) -> StringId {
    StringId::new(state.name())
}

/// The UI screen that is open while the game is in a state or pause
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct StateScreenItem {
    /// Game state or pause
    pub state: StringId,
    /// The screen file (.ui.json)
    pub screen: UiScreenPath,
}

/// The game's flow state (menu, playing, game over)
///
/// Two states side by side: the flow state the game is in, and the pause over it (its menu, settings or bag), if any. A
/// paused game is still in its flow state, so pausing and resuming run only the pause's own `on_enter` and `on_exit`
/// systems. A pause lives inside a flow state and ends when that state changes.
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(key = GameplayKey)]
pub struct GameState {
    /// Every state of the game, in order
    pub states: Vec<StringId>,
    /// State a scene begins in, unless its InitialGameState names another
    pub default: StringId,
    /// State the game is in
    pub current: Option<StringId>,
    /// State left this tick
    pub exited: Option<StringId>,
    /// State entered this tick
    pub entered: Option<StringId>,
    /// Every pause of the game (its menu, settings), in order
    pub pause_states: Vec<StringId>,
    /// The pause over the state, if any
    pub pause: Option<StringId>,
    /// Pause left this tick
    pub pause_exited: Option<StringId>,
    /// Pause entered this tick
    pub pause_entered: Option<StringId>,
    /// The UI screen of each state and pause that has one
    pub screens: Vec<StateScreenItem>,
    /// How many of the host's changes this machine went along with
    pub changes: u32,
}

/// The state the host is in, which the other machines of a multiplayer game enter too. A pause is of one machine alone:
/// its menu opens there, and the game goes on
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Keep)]
pub struct GameStateOfHost {
    #[field(transient, replicated)]
    pub current: Option<StringId>,
    /// Counts what the host entered, also the same state again
    #[field(transient, replicated)]
    pub changes: u32,
}

impl GameState {
    pub fn has(&self, state: StringId) -> bool {
        self.states.contains(&state)
    }
    pub fn has_pause(&self, pause: StringId) -> bool {
        self.pause_states.contains(&pause)
    }
    pub fn is_paused(&self) -> bool {
        self.pause.is_some()
    }
    /// Whether the time of the game stands still under its pause. In a multiplayer game it goes on for all.
    pub fn is_stopped(world: &World) -> bool {
        let state = world.resource::<Self>();
        let multiplayer = world.resource::<Multiplayer>();
        state.is_some_and(Self::is_paused)
            && multiplayer.is_none_or(|game| game.state == MultiplayerState::Offline)
    }
    /// Whether the game is in this state or this pause.
    pub fn is_in(&self, state: impl NamedEnum) -> bool {
        let state = Some(state_name(state));
        self.current == state || self.pause == state
    }
    pub fn screen_of(&self, state: StringId) -> Option<&UiScreenPath> {
        self.screens
            .iter()
            .find(|item| item.state == state)
            .map(|item| &item.screen)
    }

    /// Puts the game into a state and pause that it does not enter now: a load or replay goes on in it.
    pub fn go_on_in(&mut self, state: Option<StringId>, pause: Option<StringId>) {
        self.current = state;
        self.pause = pause;
        self.forget_changes();
    }

    fn forget_changes(&mut self) {
        self.exited = None;
        self.entered = None;
        self.pause_exited = None;
        self.pause_entered = None;
    }

    fn enter_pause(&mut self, next: Option<StringId>) {
        self.pause_exited = self.pause.or(self.pause_exited);
        self.pause = next;
        self.pause_entered = next;
    }

    fn change_pause(&mut self, next: Option<StringId>) {
        if let Some(unknown) = next.filter(|&next| !self.has_pause(next)) {
            error!("GamePauseRequest to unknown pause '{unknown}' refused");
        } else if self.current.is_none() {
            error!("GamePauseRequest refused: the game is in no state to pause");
        } else {
            self.enter_pause(next);
        }
    }
}

/// The game state that a play started in this scene begins in, instead of the game's default state: the title, for
/// example. A scene that a running game loads does not change its state
#[derive(Clone, Debug, Reflect, Component)]
pub struct InitialGameState {
    /// A name from GameState.states
    pub state: StringId,
}

/// Leaves the game's flow state and enters the next one, also when it is the same state (a restart). A pause ends with
/// the state it is over. In a multiplayer game the host decides, and every machine enters the state
#[derive(Clone, Debug, Reflect)]
pub struct GameStateChangeRequest {
    /// State to enter: a name from GameState.states
    pub next: StringId,
}
impl Request for GameStateChangeRequest {}

impl GameStateChangeRequest {
    pub fn to(next: impl NamedEnum) -> Self {
        Self {
            next: state_name(next),
        }
    }
}

/// Pauses the game, changes its pause, or resumes it; its flow state stays. In a multiplayer game only the menu of the
/// pause opens, on this machine, and the game goes on
#[derive(Clone, Debug, Reflect)]
pub struct GamePauseRequest {
    /// Pause to enter: a name from GameState.pause_states; without one the game resumes
    pub next: Option<StringId>,
}
impl Request for GamePauseRequest {}

impl GamePauseRequest {
    pub fn to(next: impl NamedEnum) -> Self {
        Self {
            next: Some(state_name(next)),
        }
    }
    pub fn resume() -> Self {
        Self::default()
    }
}

/// Loads a scene, or the current one again, once the tick ends
#[derive(Clone, Debug, Reflect)]
pub struct SceneLoadRequest {
    /// Scene to load (engine:// or game://); without one the current scene loads again
    pub path: Option<ScenePath>,
    /// Game state entered on the tick after the load; without one the state stays
    pub next_state: Option<StringId>,
}
impl Request for SceneLoadRequest {}

/// Quits the game, as a menu's Quit button does: the program ends after the frame; in the Editor play stops
#[derive(Clone, Debug, Reflect)]
pub struct GameQuitRequest {}
impl Request for GameQuitRequest {}

/// Despawns the entity and its children when the game leaves a flow state
#[derive(Clone, Debug, Reflect, Component)]
pub struct DespawnOnExit {
    /// Game state or pause (a name from GameState.states or pause_states) whose end removes the entity
    pub state: StringId,
}

pub fn register_game_state_types(world: &mut World) {
    world.register_game_resource::<GameStateOfHost>();
    world.register::<InitialGameState>();
    world.register::<DespawnOnExit>();
    world.register_request::<GameStateChangeRequest>();
    world.register_request::<GamePauseRequest>();
    world.register_request::<SceneLoadRequest>();
    world.register_request::<GameQuitRequest>();
}

pub(crate) fn change_game_state(
    entities: &Entities,
    state: Option<ResMut<GameState>>,
    mut of_host: ResMut<GameStateOfHost>,
    initial_states: Query<&InitialGameState>,
    mut state_requests: Taker<GameStateChangeRequest>,
    mut pause_requests: Taker<GamePauseRequest>,
) {
    let asked = state_requests.take_last();
    let asked_pause = pause_requests.take_last();
    let Some(mut state) = state else {
        if asked.is_some() || asked_pause.is_some() {
            warn!("Game state request dropped: the game registered no game state");
        }
        return;
    };
    state.forget_changes();
    let is_host = entities.is_host();
    let mut next = None;
    if !is_host {
        let is_new = of_host.changes != state.changes || of_host.current != state.current;
        next = of_host.current.filter(|_| is_new);
    } else if state.current.is_none() {
        next = Some(state.default);
        if let Some(initial) = initial_states.first() {
            if state.has(initial.state) {
                next = Some(initial.state);
            } else {
                error!(
                    "InitialGameState names '{}', which is no state of the game; it starts in '{}'",
                    initial.state, state.default
                );
            }
        }
    }
    if let Some(asked) = asked.filter(|_| is_host) {
        if state.has(asked.next) {
            next = Some(asked.next);
        } else {
            error!(
                "GameStateChangeRequest to unknown state '{}' refused",
                asked.next
            );
        }
    }
    if next.is_some() {
        state.enter_pause(None);
        state.exited = state.current;
        state.current = next;
        state.entered = next;
    }
    if let Some(asked) = asked_pause {
        state.change_pause(asked.next);
    }
    if !is_host {
        state.changes = of_host.changes;
    } else if state.entered.is_some() || of_host.current != state.current {
        of_host.current = state.current;
        of_host.changes = of_host.changes.wrapping_add(1);
        state.changes = of_host.changes;
    }
}

/// Everyone says anew in each state that they are ready.
fn forget_who_is_ready(
    state: Option<Res<GameState>>,
    steering: Steering,
    mut players: Query<(EntityId, &mut Player)>,
) {
    if state.is_none_or(|state| state.entered.is_none()) {
        return;
    }
    for (entity, player) in &mut players {
        if player.is_ready && !steering.is_elsewhere(entity) {
            player.is_ready = false;
        }
    }
}

pub(crate) fn despawn_on_exit(
    entities: &Entities,
    commands: Commands,
    state: Option<Res<GameState>>,
    marked: Query<(EntityId, &DespawnOnExit)>,
) {
    let Some(state) = state else {
        return;
    };
    if state.exited.is_none() && state.pause_exited.is_none() {
        return;
    }
    for (entity, DespawnOnExit { state: until }) in &marked {
        let until = *until;
        if until.is_empty() {
            continue;
        }
        if [state.exited, state.pause_exited].contains(&Some(until)) {
            commands.despawn(entity);
        } else if !state.has(until) && !state.has_pause(until) {
            error!(
                "DespawnOnExit of entity {} never despawns it: the game has no state or pause '{until}'",
                entities.expect_uuid(entity)
            );
        }
    }
}

fn change_state_screens(
    state: Option<Res<GameState>>,
    mut opens: Sender<OpenScreenRequest>,
    mut closes: Sender<CloseScreenRequest>,
) {
    let Some(state) = state else {
        return;
    };
    for (exited, entered) in [
        (state.exited, state.entered),
        (state.pause_exited, state.pause_entered),
    ] {
        let closed = exited.and_then(|exited| state.screen_of(exited));
        let opened = entered.and_then(|entered| state.screen_of(entered));
        // A screen that the next state also has stays as it is; a state entered again opens its screen anew.
        if exited != entered && closed == opened {
            continue;
        }
        if let Some(path) = closed.cloned() {
            closes.send(CloseScreenRequest { path });
        }
        if let Some(path) = opened.cloned() {
            opens.send(OpenScreenRequest { path });
        }
    }
}

pub(crate) const APPLY_PAUSE_EXIT: &str = "gameplay.apply_pause_exit";
pub(crate) const APPLY_STATE_EXIT: &str = "gameplay.apply_state_exit";
pub(crate) const APPLY_STATE_ENTER: &str = "gameplay.apply_state_enter";

pub fn add_game_state_systems(systems: &mut Scheduler) {
    let stage = SystemStage::StateTransition;
    systems
        .add_with(&GAMEPLAY_WRITE, stage, change_game_state)
        .in_pause(WhilePaused::RunsInGamePause);
    systems
        .add(stage, despawn_on_exit)
        .before(APPLY_STATE_EXIT)
        .in_pause(WhilePaused::RunsInGamePause);
    systems
        .add_with(&GAMEPLAY_WRITE, stage, forget_who_is_ready)
        .before(APPLY_PAUSE_EXIT)
        .in_pause(WhilePaused::RunsInGamePause);
    systems
        .add(stage, change_state_screens)
        .in_pause(WhilePaused::RunsInGamePause);
    for name in [APPLY_PAUSE_EXIT, APPLY_STATE_EXIT, APPLY_STATE_ENTER] {
        systems.add_sync_point(name, stage);
    }
}
