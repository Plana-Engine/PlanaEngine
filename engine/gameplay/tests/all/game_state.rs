use log::Level;
use plana_core::asset_path::UiScreenPath;
use plana_core::json_object;
use plana_core::logging::capture;
use plana_core::math::Vec2;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::game_state::{
    DespawnOnExit, GamePauseRequest, GameState, GameStateChangeRequest, InitialGameState,
};
use plana_gameplay::player::Player;
use plana_gameplay::ui::{CloseScreenRequest, OpenScreenRequest};
use plana_physics::character::{CharacterMoveInput, CharacterMovement};
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut};
use plana_world::{NamedEnum, Reflect, Resource};

use crate::{Session, id};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
enum Flow {
    #[default]
    Menu,
    Playing,
    GameOver,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
enum Pause {
    #[default]
    Paused,
    Settings,
}

/// Test game resource: what the flow game's systems saw
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct FlowLog {
    menu_entered: u32,
    menu_exited: u32,
    marked_on_menu_exit: u32,
    playing_entered: u32,
    marked_on_playing_enter: u32,
    playing_ticks: u32,
    game_over_entered: u32,
    pause_entered: u32,
    pause_exited: u32,
    pause_ticks: u32,
    other_ticks: u32,
    waiting_ticks: u32,
}

fn enter_menu(mut log: ResMut<FlowLog>) {
    log.menu_entered += 1;
}
fn exit_menu(mut log: ResMut<FlowLog>, marked: Query<&DespawnOnExit>) {
    log.menu_exited += 1;
    log.marked_on_menu_exit += marked.iter().count() as u32;
}
fn enter_playing(mut log: ResMut<FlowLog>, marked: Query<&DespawnOnExit>) {
    log.playing_entered += 1;
    log.marked_on_playing_enter += marked
        .iter()
        .filter(|marked| marked.state == id("Menu"))
        .count() as u32;
}
fn play(mut log: ResMut<FlowLog>, state: Res<GameState>) {
    assert!(state.is_in(Flow::Playing));
    log.playing_ticks += 1;
}
fn enter_game_over(mut log: ResMut<FlowLog>) {
    log.game_over_entered += 1;
}
fn enter_pause(mut log: ResMut<FlowLog>) {
    log.pause_entered += 1;
}
fn exit_pause(mut log: ResMut<FlowLog>) {
    log.pause_exited += 1;
}
fn run_pause_menu(mut log: ResMut<FlowLog>, time: Res<FixedTime>) {
    assert_eq!(time.delta_sec, 0.0);
    log.pause_ticks += 1;
}
fn count_other(mut log: ResMut<FlowLog>) {
    log.other_ticks += 1;
}

fn wait(mut log: ResMut<FlowLog>, state: Res<GameState>) {
    assert!(!state.is_in(Flow::Playing));
    log.waiting_ticks += 1;
}

struct FlowGame;
impl Game for FlowGame {
    fn name(&self) -> &'static str {
        "flow_game"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.states(Flow::Menu);
        types.pauses::<Pause>();
        types.resource::<FlowLog>();
        types.screen(Flow::Menu, screen("title"));
        types.screen(Flow::GameOver, screen("title"));
        types.screen(Pause::Paused, screen("pause"));
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.on_enter(Flow::Menu, enter_menu);
        systems.on_exit(Flow::Menu, exit_menu);
        systems.on_enter(Flow::Playing, enter_playing);
        systems
            .during_state(Flow::Playing)
            .add(SystemStage::PrePhysics, play);
        systems.on_enter(Flow::GameOver, enter_game_over);
        systems.on_enter(Pause::Paused, enter_pause);
        systems.on_exit(Pause::Paused, exit_pause);
        systems
            .during_state(Pause::Paused)
            .add(SystemStage::Input, run_pause_menu);
        systems
            .during_state([Flow::Menu, Flow::GameOver])
            .add(SystemStage::PrePhysics, wait);
        systems
            .add(SystemStage::PrePhysics, count_other)
            .before(wait)
            .before("flow_game.play");
    }
}

fn screen(name: &str) -> UiScreenPath {
    UiScreenPath::from_text(format!("game://ui/{name}.ui.json"))
}

fn log_of(session: &Session) -> &FlowLog {
    session.world.resource().unwrap()
}

fn started() -> Session {
    Session::new(&FlowGame)
}

fn mark(session: &mut Session, name: &str, state: &str) -> plana_world::entity::EntityId {
    let entity = session.world.spawn(name);
    session
        .world
        .insert(entity, DespawnOnExit { state: id(state) });
    entity
}

#[test]
fn systems_follow_the_state_and_marked_entities_leave_with_it() {
    let mut session = started();
    assert_eq!(
        session.state().states,
        ["Menu", "Playing", "GameOver"].map(id)
    );
    assert!(session.state().current.is_none());
    let menu_camera = mark(&mut session, "MenuCamera", "Menu");
    let level = mark(&mut session, "Level", "GameOver");

    session.tick();
    assert_eq!(session.state().current, Some(id("Menu")));
    assert_eq!(session.state().entered, Some(id("Menu")));
    assert!(session.state().exited.is_none());
    session.tick();
    assert!(session.state().entered.is_none());
    assert_eq!(log_of(&session).menu_entered, 1);
    assert_eq!(log_of(&session).playing_ticks, 0);

    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::Playing));
    session.tick();
    assert_eq!(session.state().exited, Some(id("Menu")));
    assert!(!session.world.entities().is_alive(menu_camera));
    assert!(session.world.entities().is_alive(level));
    let log = log_of(&session);
    assert_eq!((log.menu_exited, log.marked_on_menu_exit), (1, 2));
    assert_eq!((log.playing_entered, log.marked_on_playing_enter), (1, 0));
    assert_eq!(log.playing_ticks, 0);
    session.tick();
    assert_eq!(log_of(&session).playing_ticks, 1);

    session
        .world
        .send_request_json("GameStateChangeRequest", &json_object! {"Next": "Nowhere"})
        .unwrap();
    session.tick();
    assert_eq!(session.state().current, Some(id("Playing")));
    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::Playing));
    session.tick();
    assert_eq!(session.state().exited, Some(id("Playing")));
    assert_eq!(session.state().entered, Some(id("Playing")));
    assert_eq!(log_of(&session).playing_entered, 2);
    assert_eq!(log_of(&session).playing_ticks, 3);
    assert_eq!(log_of(&session).waiting_ticks, 2);

    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::Menu));
    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::GameOver));
    session.tick();
    assert_eq!(session.state().current, Some(id("GameOver")));
    assert_eq!(log_of(&session).game_over_entered, 1);
    assert_eq!(log_of(&session).menu_entered, 1);

    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::Menu));
    session.tick();
    assert_eq!(log_of(&session).menu_entered, 2);
    assert_eq!(log_of(&session).waiting_ticks, 3, "in Menu and in GameOver");
    assert!(!session.world.entities().is_alive(level));
}

#[test]
fn a_request_before_the_first_tick_enters_that_state_instead() {
    let mut session = started();
    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::Playing));
    session.tick();
    assert_eq!(session.state().current, Some(id("Playing")));
    assert!(session.state().exited.is_none());
    assert_eq!(log_of(&session).playing_entered, 1);
    assert_eq!(log_of(&session).menu_entered, 0);
    assert_eq!(log_of(&session).menu_exited, 0);

    let mut mistaken = started();
    mistaken.world.send_request(GameStateChangeRequest {
        next: id("Nowhere"),
    });
    mistaken.tick();
    assert_eq!(mistaken.state().current, Some(id("Menu")));
    assert_eq!(log_of(&mistaken).menu_entered, 1);
}

#[test]
fn a_players_character_stops_when_the_state_that_moved_it_ends() {
    let mut session = started();
    let mut add_walker = |name| {
        let walker = session.world.spawn(name);
        session.world.insert(walker, Transform::default());
        session.world.insert(walker, CharacterMovement::default());
        let asked = CharacterMoveInput {
            move_input: Vec2::new(0.0, 1.0),
            crouch: true,
            ..CharacterMoveInput::default()
        };
        session.world.insert(walker, asked);
        walker
    };
    let [hero, npc] = ["Hero", "Npc"].map(&mut add_walker);
    let player = session.world.spawn("Player");
    let controlled = session.world.entities().make_ref(hero);
    session.world.insert(
        player,
        Player {
            controlled: Some(controlled),
            ..Player::default()
        },
    );
    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::GameOver));
    session.tick();

    let asked = |walker| session.world.expect::<CharacterMoveInput>(walker);
    assert_eq!(asked(hero).move_input, Vec2::ZERO);
    assert!(!asked(hero).crouch);
    assert_eq!(asked(npc).move_input, Vec2::new(0.0, 1.0));
    assert!(asked(npc).crouch);
}

fn started_in(state: &str) -> Session {
    let mut session = started();
    let title = session.world.spawn("Title");
    session
        .world
        .insert(title, InitialGameState { state: id(state) });
    session.tick();
    session
}

#[test]
fn a_scene_begins_in_the_default_state_or_in_the_one_it_names() {
    let mut session = started();
    session.tick();
    assert_eq!(session.state().current, Some(id("Menu")));

    let mut session = started_in("Playing");
    assert_eq!(session.state().current, Some(id("Playing")));
    assert_eq!(log_of(&session).playing_entered, 1);
    assert_eq!(log_of(&session).menu_entered, 0);

    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::GameOver));
    session.ticks(3);
    assert_eq!(session.state().current, Some(id("GameOver")));
}

#[test]
fn a_scene_that_names_an_unknown_state_says_so_and_begins_in_the_default_one() {
    let (session, lines) = capture(|| started_in("Plying"));
    assert_eq!(session.state().current, Some(id("Menu")));
    assert!(
        lines
            .iter()
            .any(|(level, text)| *level == Level::Error && text.contains("'Plying'"))
    );
}

#[test]
fn a_pause_stops_the_game_while_its_own_systems_go_on() {
    let mut session = started();
    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::Playing));
    session.ticks(3);
    let before = log_of(&session).clone();

    session
        .world
        .send_request(GamePauseRequest::to(Pause::Paused));
    session.tick();
    assert!(session.state().is_paused());
    assert!(session.state().is_in(Flow::Playing));
    assert!(session.state().is_in(Pause::Paused));
    session.ticks(10);
    let log = log_of(&session);
    assert_eq!((log.pause_entered, log.pause_exited), (1, 0));
    assert_eq!(log.pause_ticks, 10);
    assert_eq!(log.playing_ticks, before.playing_ticks + 1);
    assert_eq!(log.other_ticks, before.other_ticks + 1);

    session
        .world
        .send_request(GamePauseRequest::to(Pause::Settings));
    session.tick();
    assert_eq!(session.state().pause_exited, Some(id("Paused")));
    assert_eq!(log_of(&session).pause_exited, 1);
    session.world.send_request(GamePauseRequest::resume());
    session.ticks(2);
    assert!(!session.state().is_paused());
    assert_eq!(log_of(&session).playing_ticks, before.playing_ticks + 2);
    assert_eq!(log_of(&session).playing_entered, before.playing_entered);
}

#[test]
fn a_change_of_the_state_ends_the_pause_over_it() {
    let mut session = started();
    session.tick();
    session
        .world
        .send_request(GamePauseRequest::to(Pause::Paused));
    session.tick();
    let over_menu = mark(&mut session, "PauseLight", "Paused");
    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::Playing));
    session.tick();
    assert!(!session.state().is_paused());
    assert_eq!(session.state().pause_exited, Some(id("Paused")));
    assert_eq!(log_of(&session).pause_exited, 1);
    assert_eq!(log_of(&session).menu_exited, 1);
    assert!(!session.world.entities().is_alive(over_menu));
}

#[test]
fn the_pause_of_tools_stops_the_pause_menu_too_and_keeps_the_requests() {
    let mut session = started();
    session.tick();
    session
        .world
        .send_request(GamePauseRequest::to(Pause::Paused));
    session.ticks(2);
    let ticks = log_of(&session).pause_ticks;
    session.paused_by_tools = true;
    session.world.send_request(GamePauseRequest::resume());
    session.ticks(4);
    assert!(session.state().is_paused());
    assert_eq!(log_of(&session).pause_ticks, ticks);
    session.paused_by_tools = false;
    session.tick();
    assert!(!session.state().is_paused());
}

#[test]
fn a_state_opens_its_screen_and_closes_it_unless_the_next_one_has_it_too() {
    let mut session = started();
    let changes = |session: &mut Session| {
        session.tick();
        let opened: Vec<_> = session.world.take_requests::<OpenScreenRequest>();
        let closed: Vec<_> = session.world.take_requests::<CloseScreenRequest>();
        (
            opened
                .into_iter()
                .map(|request| request.path)
                .collect::<Vec<_>>(),
            closed
                .into_iter()
                .map(|request| request.path)
                .collect::<Vec<_>>(),
        )
    };
    let title = || vec![screen("title")];
    let pause = || vec![screen("pause")];
    assert_eq!(changes(&mut session), (title(), vec![]));
    assert_eq!(changes(&mut session), (vec![], vec![]));
    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::GameOver));
    assert_eq!(changes(&mut session), (vec![], vec![]));
    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::GameOver));
    assert_eq!(changes(&mut session), (title(), title()));
    session
        .world
        .send_request(GamePauseRequest::to(Pause::Paused));
    assert_eq!(changes(&mut session), (pause(), vec![]));
    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::Playing));
    assert_eq!(
        changes(&mut session),
        (vec![], vec![screen("title"), screen("pause")])
    );
}

#[test]
fn a_mark_that_names_no_state_says_so() {
    let mut session = started();
    let misspelled = mark(&mut session, "Misspelled", "Meun");
    mark(&mut session, "Later", "Playing");
    session.ticks(2);
    let uuid = session
        .world
        .entities()
        .uuid(misspelled)
        .unwrap()
        .to_string();
    session
        .world
        .send_request(GameStateChangeRequest::to(Flow::Playing));
    let ((), logged) = capture(|| session.ticks(3));
    let errors: Vec<_> = logged
        .iter()
        .filter(|(level, _)| *level == Level::Error)
        .collect();
    assert_eq!(errors.len(), 1, "{errors:?}");
    assert!(errors[0].1.contains(&uuid) && errors[0].1.contains("'Meun'"));
}
