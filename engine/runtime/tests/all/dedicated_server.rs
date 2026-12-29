//! A server at which nobody plays, and the people who join it.

use plana_core::asset_path::ScenePath;
use plana_core::math::Vec2;
use plana_core::person_id::PersonId;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::game_state::{GameState, SceneLoadRequest, state_name};
use plana_gameplay::multiplayer::MultiplayerState;
use plana_gameplay::player::Player;
use plana_net::LineConditions;
use plana_net::loopback::LoopbackNetwork;
use plana_net::transport::NetAddress;
use plana_playtest::multiplayer::GameMachine;

use crate::game_flow_together::{Flow, RoundsGame, be_ready, change};
use crate::multiplayer::{ARENA, Disk, FIELD};

const OWNER: PersonId = person(9);
const fn person(number: u64) -> PersonId {
    PersonId(Uuid {
        high: number,
        low: number,
    })
}

struct Served {
    disk: Disk,
    network: LoopbackNetwork,
    address: NetAddress,
    server: GameMachine,
    guests: Vec<(PersonId, GameMachine)>,
}

impl Served {
    fn new() -> Self {
        let disk = Disk::new();
        let mut config = disk.config("server", Some(FIELD));
        config.is_server = true;
        let mut server = GameMachine::new(Box::new(RoundsGame), OWNER, config);
        let network = LoopbackNetwork::new(LineConditions {
            latency_sec: 0.03,
            loss_rate: 0.03,
            ..LineConditions::default()
        });
        let transport = network.make_transport();
        let address = transport.address();
        server.host_game_over(Box::new(transport), 4).unwrap();
        Self {
            disk,
            network,
            address,
            server,
            guests: Vec::new(),
        }
    }
    fn join(&mut self, number: u64) {
        let config = self.disk.config(&format!("guest{number}"), None);
        let mut guest = GameMachine::new(Box::new(RoundsGame), person(number), config);
        let transport = Box::new(self.network.make_transport());
        guest.join_game_over(transport, self.address).unwrap();
        self.guests.push((person(number), guest));
        self.frames(90);
    }
    fn frames(&mut self, count: u32) {
        for _ in 0..count {
            self.network.advance_time(1.0 / 60.0);
            self.server.frame();
            for (_, guest) in &mut self.guests {
                guest.frame();
            }
        }
    }
    fn connected(&self) -> usize {
        let players = self.server.world.query::<&Player>();
        players.iter().filter(|player| player.connected).count()
    }
    fn flow(&self) -> Option<StringId> {
        self.server.world.resource::<GameState>().unwrap().current
    }
}

#[test]
fn a_server_has_no_player_and_gives_every_place_to_those_who_join() {
    let mut game = Served::new();
    game.frames(30);
    assert_eq!(game.server.state(), MultiplayerState::Hosting);
    assert_eq!(game.server.world.query::<&Player>().iter().count(), 0);

    for number in 1..=5 {
        game.join(number);
    }
    assert_eq!(game.connected(), 4);
    let (_, refused) = game.guests.pop().unwrap();
    assert_eq!(refused.state(), MultiplayerState::Offline);
    assert_eq!(
        refused.multiplayer().end_reason,
        Some(StringId::new("Full"))
    );

    // Everyone sees everyone, and each steers their own.
    let before: Vec<_> = (1..=4)
        .map(|number| game.server.place_of(person(number)))
        .collect();
    for (_, guest) in &mut game.guests {
        guest.stick = Vec2::new(0.0, 1.0);
    }
    game.frames(30);
    for (_, guest) in &mut game.guests {
        guest.stick = Vec2::ZERO;
    }
    game.frames(60);
    for (number, before) in (1..=4).zip(before) {
        let place = game.server.place_of(person(number));
        assert!(
            place.distance_to(before) > 0.5,
            "person {number} stood still"
        );
        for (_, guest) in &game.guests {
            assert!(guest.place_of(person(number)).distance_to(place) < 0.05);
        }
    }
}

#[test]
fn an_empty_server_waits_and_goes_on_with_whoever_comes() {
    let mut game = Served::new();
    change(&mut game.server, Flow::Lobby);
    game.frames(60);
    assert_eq!(game.flow(), Some(state_name(Flow::Lobby)));

    game.join(1);
    let (_, guest) = &mut game.guests[0];
    be_ready(guest, person(1));
    game.frames(30);
    assert_eq!(game.flow(), Some(state_name(Flow::Round)));

    // The next level, and nobody there for a while.
    game.server.world.send_request(SceneLoadRequest {
        path: Some(ScenePath::from_text(ARENA)),
        next_state: Some(state_name(Flow::Round)),
    });
    game.frames(120);
    let character = |game: &Served| {
        let world = &game.server.world;
        world.entities().uuid(game.server.character_of(person(1)))
    };
    let left = character(&game);
    game.guests[0].1.leave_game();
    game.frames(30);
    assert_eq!(game.connected(), 0);
    game.guests.clear();
    game.frames(120);
    assert_eq!(game.flow(), Some(state_name(Flow::Round)));

    game.join(1);
    assert_eq!(game.connected(), 1);
    assert_eq!(character(&game), left);
    assert_eq!(game.guests[0].1.state(), MultiplayerState::Joined);
    assert_eq!(game.server.world.query::<&Player>().iter().count(), 1);
}
