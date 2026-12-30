//! The flow of a game of several machines: lobby, round, end, and who may come and go.

use plana_core::asset_path::ScenePath;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::game_state::{
    GamePauseRequest, GameState, GameStateChangeRequest, SceneLoadRequest, state_name,
};
use plana_gameplay::multiplayer::{KickPlayerRequest, LeaveGameRequest, MultiplayerState};
use plana_gameplay::player::{Player, Players};
use plana_playtest::multiplayer::{ANN, BEN, GameMachine, GameTable};
use plana_world::NamedEnum;
use plana_world::entity::EntityId;
use plana_world::system::SystemStage::Gameplay;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut, Sender};
use plana_world::{Reflect, Resource};

use crate::multiplayer::{ARENA, Disk, FIELD, FieldGame};

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
pub enum Flow {
    #[default]
    Title,
    Lobby,
    Round,
    Over,
}
#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
enum Pause {
    #[default]
    Menu,
}

/// Test game resource
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Keep)]
struct Rounds {
    /// Entered on this machine
    entered: Vec<StringId>,
    left: u32,
    #[field(replicated)]
    ticks: u32,
}

fn begin_when_ready(players: Players, mut changes: Sender<GameStateChangeRequest>) {
    if players.is_everyone_ready() {
        changes.send(GameStateChangeRequest::to(Flow::Round));
    }
}
fn note_lobby(mut rounds: ResMut<Rounds>) {
    rounds.entered.push(state_name(Flow::Lobby));
}
fn note_round(mut rounds: ResMut<Rounds>) {
    rounds.entered.push(state_name(Flow::Round));
    rounds.ticks = 0;
}
fn note_end(mut rounds: ResMut<Rounds>) {
    rounds.left += 1;
}
fn play_round(mut rounds: ResMut<Rounds>, time: Res<FixedTime>) {
    assert!(time.delta_sec > 0.0);
    rounds.ticks += 1;
}

pub struct RoundsGame;
impl Game for RoundsGame {
    fn name(&self) -> &'static str {
        "field"
    }
    fn register_types(&self, types: &mut GameTypes) {
        FieldGame.register_types(types);
        types.resource::<Rounds>();
        types.states(Flow::Title);
        types.pauses::<Pause>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        FieldGame.add_systems(systems);
        systems.on_enter(Flow::Lobby, note_lobby);
        systems
            .on_enter(Flow::Round, note_round)
            .after("field.note_lobby");
        systems.on_exit(Flow::Round, note_end);
        systems
            .during_state(Flow::Lobby)
            .add(Gameplay, begin_when_ready);
        systems.during_state(Flow::Round).add(Gameplay, play_round);
    }
}

/// Ben joins from his own title.
fn table() -> (Disk, GameTable) {
    let disk = Disk::new();
    let host = GameMachine::new(Box::new(RoundsGame), ANN, disk.config("host", Some(FIELD)));
    let guest = ben(&disk, "guest");
    let mut table = GameTable::new(host, guest);
    table.wait_for_both_characters();
    change(&mut table.host, Flow::Lobby);
    table.frames(30);
    (disk, table)
}
fn ben(disk: &Disk, folder: &str) -> GameMachine {
    let mut guest = GameMachine::new(Box::new(RoundsGame), BEN, disk.config(folder, Some(ARENA)));
    for _ in 0..5 {
        guest.frame();
    }
    guest
}

pub fn change(machine: &mut GameMachine, next: Flow) {
    machine.world.send_request(GameStateChangeRequest::to(next));
}
fn flow_of(machine: &GameMachine) -> &GameState {
    machine.world.resource().unwrap()
}
fn rounds_of(machine: &GameMachine) -> &Rounds {
    machine.world.resource().unwrap()
}
fn player_entity(machine: &GameMachine, person: plana_core::person_id::PersonId) -> EntityId {
    let players = Players::of(&machine.world);
    let found = players.iter().find(|(_, player)| player.person == person);
    found.unwrap().0
}
pub fn be_ready(machine: &mut GameMachine, person: plana_core::person_id::PersonId) {
    let player = player_entity(machine, person);
    machine.world.get_mut::<Player>(player).unwrap().is_ready = true;
}
fn assert_both_in(table: &GameTable, flow: Flow) {
    for machine in [&table.host, &table.guest] {
        assert_eq!(flow_of(machine).current, Some(state_name(flow)));
    }
}

#[test]
fn everyone_goes_through_the_game_with_the_host() {
    let (disk, mut table) = table();
    assert_both_in(&table, Flow::Lobby);

    // One who is ready waits for the other, and a guest cannot begin alone.
    be_ready(&mut table.guest, BEN);
    change(&mut table.guest, Flow::Round);
    table.frames(30);
    assert_both_in(&table, Flow::Lobby);
    assert!(table.host.player_of(BEN).unwrap().is_ready);
    be_ready(&mut table.host, ANN);
    table.frames(30);
    assert_both_in(&table, Flow::Round);
    for machine in [&table.host, &table.guest] {
        for person in [ANN, BEN] {
            assert!(!machine.player_of(person).unwrap().is_ready);
        }
    }

    // Over, and the round anew, also straight from the round itself.
    change(&mut table.host, Flow::Over);
    table.frames(30);
    assert_both_in(&table, Flow::Over);
    change(&mut table.host, Flow::Round);
    table.frames(30);
    change(&mut table.host, Flow::Round);
    table.frames(30);
    assert_both_in(&table, Flow::Round);
    for machine in [&table.host, &table.guest] {
        let rounds = rounds_of(machine);
        assert_eq!(rounds.left, 2);
        let names: Vec<_> = rounds.entered.iter().map(|name| name.text()).collect();
        assert_eq!(names, ["Lobby", "Round", "Round", "Round"]);
    }

    // Who comes back is where the host is by now.
    table.end_guest();
    table.frames_of_host(30);
    let next_level = SceneLoadRequest {
        path: Some(ScenePath::from_text(ARENA)),
        next_state: Some(state_name(Flow::Over)),
    };
    table.host.world.send_request(next_level);
    table.frames_of_host(30);
    table.join_again(ben(&disk, "again"));
    table.wait_for_both_characters();
    table.frames(30);
    assert_both_in(&table, Flow::Over);
    change(&mut table.host, Flow::Lobby);
    table.frames(30);
    assert_both_in(&table, Flow::Lobby);
}

#[test]
fn a_pause_opens_a_menu_on_one_machine_and_the_game_goes_on() {
    let (_disk, mut table) = table();
    change(&mut table.host, Flow::Round);
    table.frames(30);
    for person in [ANN, BEN] {
        let before = rounds_of(&table.host).ticks;
        table.guest.stick = Vec2::new(1.0, 0.0);
        let start = table.host.place_of(BEN).x;
        let paused = if person == ANN {
            &mut table.host
        } else {
            &mut table.guest
        };
        paused.world.send_request(GamePauseRequest::to(Pause::Menu));
        table.frames(60);
        let is_paused = [&table.host, &table.guest].map(|machine| flow_of(machine).is_paused());
        assert_eq!(is_paused, [person == ANN, person == BEN]);
        assert!(rounds_of(&table.host).ticks >= before + 58);
        assert!(table.host.place_of(BEN).x > start + 0.5);
        for machine in [&mut table.host, &mut table.guest] {
            machine.world.send_request(GamePauseRequest::resume());
        }
        table.frames(5);
    }

    // Alone again, the pause stops the game.
    table.host.leave_game();
    table
        .host
        .world
        .send_request(GamePauseRequest::to(Pause::Menu));
    table.frames_of_host(3);
    let before = rounds_of(&table.host).ticks;
    table.frames_of_host(30);
    assert_eq!(rounds_of(&table.host).ticks, before);
}

#[test]
fn a_guest_without_a_host_is_back_at_their_title_and_knows_why() {
    let ends: [(&str, fn(&mut GameTable)); 3] = [
        ("HostLeft", |table| table.host.leave_game()),
        ("Left", |table| {
            table.guest.world.send_request(LeaveGameRequest {});
        }),
        ("Kicked", |table| {
            let ben = player_entity(&table.host, BEN);
            let player = table.host.world.entities().make_ref(ben);
            table.host.world.send_request(KickPlayerRequest { player });
        }),
    ];
    for (reason, end) in ends {
        let (_disk, mut table) = table();
        change(&mut table.host, Flow::Round);
        table.frames(30);
        end(&mut table);
        table.frames(60);
        let left = table.guest.multiplayer();
        assert_eq!(left.state, MultiplayerState::Offline);
        assert_eq!(left.end_reason, StringId::named(reason));
        assert_eq!(table.guest.scene_path(), Some(ARENA));
        let guest_flow = flow_of(&table.guest).current;
        assert_eq!(guest_flow, Some(state_name(Flow::Title)));
        assert_eq!(flow_of(&table.host).current, Some(state_name(Flow::Round)));
        assert!(table.guest.find_character(BEN).is_some());
    }
}

#[test]
fn who_was_kicked_does_not_come_back() {
    let (disk, mut table) = table();
    let ben_there = player_entity(&table.host, BEN);
    let player = table.host.world.entities().make_ref(ben_there);
    // A guest cannot kick anyone.
    table.guest.world.send_request(KickPlayerRequest { player });
    table.frames(30);
    assert_eq!(table.guest.state(), MultiplayerState::Joined);
    table.host.world.send_request(KickPlayerRequest { player });
    table.frames(30);
    assert!(!table.host.player_of(BEN).unwrap().connected);

    table.join_again(ben(&disk, "again"));
    table.frames(60);
    let refused = table.guest.multiplayer();
    assert_eq!(refused.end_reason, StringId::named("Kicked"));
    assert_eq!(table.host.state(), MultiplayerState::Hosting);
}
